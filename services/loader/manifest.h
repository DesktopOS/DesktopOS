/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Service manifests
 *   Desktop Loader
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/process.h>
#include <cstddef>
#include <filesystem/view.h>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::loader {

// The services every program may open without declaring them: what the C and C++ base libraries
// reach on a program's behalf for logging, files, starting programs and dlopen, and the system's
// time zone for local time. See library/loader.md#declared-use.
inline constexpr std::string_view kBaseline[] = {"logger", "vfs", "loader", "time"};

// Package manifest declaration. `program` is a logical name under /Desktop/Services for a program
// that provides services, and under /Desktop/Apps for one that only uses them. Services, device
// matches, startup grants and the services a program may open are declared before launch, so the
// Loader can demand-start providers and refuse what was not declared. See the parser below for
// accepted keys.
struct Declaration {
  static constexpr size_t kDefaultDmaSize = 256 * 1024;
  static constexpr size_t kMaximumDmaSize = 4 * 1024 * 1024;

  std::string program;

  // The names this program provides. Empty for an application, which is started by name and that
  // nothing opens.
  std::vector<std::string> services;

  // What this program may open beyond kBaseline, as written: `name` for a service, `name:scope`
  // for a service with a scope its provider interprets, or `prefix.*` for every service whose name
  // starts with `prefix.`. See grants() and library/loader.md#declared-use.
  std::vector<std::string> uses;

  desktop::SystemRights system = desktop::SystemRights::kNone;

  // The device identifiers this program drives, as <desktop/device_table.h> spells them, and the
  // device class it presents. Both empty for a program that is not a driver. `presents` names the
  // classes a bound device may also present under names of its own, such as a display with an
  // accelerator presenting `gpu`; the driver says at each bind which of them that device has.
  //
  // Read by the Device Manager rather than the Loader. They are in the same manifest because a
  // program's permissions belong in one place and each reader takes the keys it needs. Both readers
  // must know every key, since an unrecognized key is rejected by name, which is worth the
  // duplication.
  //
  // A driver's first service is named `driver.<name>`, which is how the Device Manager's
  // `driver.*` grant reaches it.
  std::vector<std::string> devices;
  std::string deviceClass;
  std::vector<std::string> presents;

  // The file system formats this program can read, empty for one that reads none.
  //
  // Read by the namespace rather than the Loader, like `devices`. The names are only for logging
  // which format claimed a volume: matching is done by asking each format, not by comparing names,
  // since a volume identifies itself only in its first block. A file system's first service is
  // named `filesystem.<name>`, which is how the namespace's `filesystem.*` grant reaches it.
  std::vector<std::string> filesystems;

  // Whether this driver may publish devices on its bus. Only a bus driver can see its children
  // (nothing outside a PCI driver can read configuration space), so publishing is the one thing a
  // driver tells the Device Manager, and what it publishes decides which physical addresses are
  // mapped into pagesets for others. That makes it an authority, and authorities are declared.
  bool bus = false;

  // The contiguous DMA pool size created for each device this driver takes. Zero for a driver that
  // reaches hardware only through another driver (a USB class driver, for example). Declared in the
  // manifest so a compromised driver cannot make the Device Manager allocate unbounded contiguous
  // memory.
  size_t dmaSize = kDefaultDmaSize;

  // Whether the Loader starts this service once the system volume is mounted and drivers have been
  // offered their devices, rather than when something first opens one of its names. For services
  // whose work does not wait for a caller, such as acquiring network addresses.
  bool startAtBoot = false;

  // Whether the machine cannot run on without this service. When one ends, other than by the
  // Loader ending it, the Loader restarts the machine instead of the service; the out-of-memory
  // sweep never ends one. The rest are started again. See library/loader.md#when-a-service-ends.
  bool essential = false;

  // The priority the Loader gives the service's process before its first thread runs, with the
  // Loader's own System handle: no program holds the right to raise one. See "Priority" in
  // kernel/scheduling.md.
  desktop::ProcessPriority priority = desktop::ProcessPriority::kNormal;

  // Whether the program may make memory executable and write to memory that is, as a JIT compiler
  // does. The Loader grants its process kExecute over its own address space before its first
  // thread runs; without it only the Loader places code. See library/loader.md#executable-memory.
  bool jit = false;

  // What of the namespace the program sees when it is opened, beyond what every opened program
  // sees (see openedView): subtrees, each read or written, or with `allFiles` the whole namespace,
  // which only a system manifest may ask for. A spawned program's view is its launcher's, whatever
  // this says. See library/loader.md#opened-programs.
  std::vector<filesystem::FileGrant> files;
  bool allFiles = false;

  bool operator==(const Declaration &) const = default;
};

// One way the launcher starts a program: an entry of `launch` in a manifest's `application`
// section. See apps/shell/launcher.md#application-entries.
struct LaunchEntry {
  // Bounds on what a manifest may declare, since a bundle's is read from the user volume.
  static constexpr size_t kMaximumEntries = 16;
  static constexpr size_t kMaximumName = 64;
  static constexpr size_t kMaximumArguments = 32;
  static constexpr size_t kMaximumArgument = 256;
  static constexpr size_t kMaximumKeywords = 16;
  static constexpr size_t kMaximumKeyword = 32;
  static constexpr size_t kMaximumIcon = 64;

  // The row's text.
  std::string name;

  // Passed after the program's name, without expansion.
  std::vector<std::string> arguments;

  // Other words the launcher matches the entry by.
  std::vector<std::string> keywords;

  // An icon's name, or empty for the generic one.
  std::string icon;

  bool operator==(const LaunchEntry &) const = default;
};

// What a program opens when the Open service chooses it for a file or a URL: the `opens` member of
// a manifest's `application` section. See services/open.md#handlers.
struct Opens {
  // Bounds on what a manifest may declare, since a bundle's is read from the user volume.
  static constexpr size_t kMaximumTypes = 64;
  static constexpr size_t kMaximumSchemes = 16;
  static constexpr size_t kMaximumRelated = 16;
  static constexpr size_t kMaximumExtension = 16;

  // Media types, each a type of the registry or a family of them: the program opens files of these
  // and of every type that conforms to one.
  std::vector<std::string> types;

  // URL schemes, in lower case and without the colon.
  std::vector<std::string> schemes;

  // Extensions, in lower case and without the dot, of the files beside one it is given that it is
  // given to read too: `srt` gives a video player movie.srt and movie.en.srt with movie.mkv. See
  // services/open.md#related-files.
  std::vector<std::string> related;

  bool operator==(const Opens &) const = default;
};

// A manifest's `application` section: what describes the program to people and the desktop rather
// than what it may do. The Loader, Device Manager and Vfs know the key but never read inside it, so
// nothing here can fail a launch or the installed catalog; parseApplication is for the desktop's
// readers.
struct Application {
  // Bounds on `reasons`, which a bundle's manifest gives.
  static constexpr size_t kMaximumReasons = 32;
  static constexpr size_t kMaximumReasonKey = 256;
  static constexpr size_t kMaximumReason = 200;

  // What people call the program, as Settings' VPN page, the Open service's choices and the bar
  // name it, when its first launch entry's name is not that or it has none; empty for one that
  // gives none. See shownName. Never on its review sheet or the Privacy page, which name a bundle
  // by its directory (services/policy.md#the-review-sheet).
  std::string name;

  std::vector<LaunchEntry> launch;

  Opens opens;

  // Why the program needs what it declares, which its review sheet shows beside each: keyed by a
  // `uses` entry as written, `jit`, or a folder's path in `files`. See
  // security.md#the-review-sheet.
  std::vector<std::pair<std::string, std::string>> reasons;

  // `"instances": "single"`: one running instance at a time, which the Open service gives each
  // later opening rather than starting another (services/open.md#single-instances). False for
  // `"multiple"`, the default, where every opening starts a process.
  bool single = false;

  bool operator==(const Application &) const = default;
};

// A manifest's `media` section: what a media extension reads and decodes, which the Media service
// starts it for (library/media/extensions.md). As with `application`, the Loader knows the key but
// never reads inside it; parseMedia is for the application catalog, which checks the names against
// the system's own (<media/streams.h>).
struct Media {
  // Bounds on each list.
  static constexpr size_t kMaximumClaims = 128;
  static constexpr size_t kMaximumName = 64;

  // The media types of the containers it reads, and the codecs it decodes by their manifest names.
  std::vector<std::string> reads;
  std::vector<std::string> decodes;

  bool empty() const { return reads.empty() && decodes.empty(); }
  bool operator==(const Media &) const = default;
};

// A manifest's `tunnel` section: that the bundle provides a network tunnel, as a VPN client does,
// and how the network service has it started (services/network.md#providers). As with `media`, the
// Loader knows the key but never reads inside it; parseTunnel is for the application catalog.
struct Tunnel {
  // Whether there is such a section.
  bool provided = false;

  // Passed after the program's name, without expansion, within a launch entry's bounds.
  std::vector<std::string> arguments;

  bool operator==(const Tunnel &) const = default;
};

// A manifest's `linux` section: that the bundle is a Linux tool, a command in an image's
// environment rather than a program of its own, which runs in a Linux guest given what the manifest
// declares (services/vms.md#linux-tools). As with `tunnel`, the Loader knows the key but never
// reads inside it; parseLinuxTool is for the application catalog and the Policy service.
struct LinuxTool {
  static constexpr size_t kMaximumImage = 200;

  // Whether there is such a section.
  bool provided = false;

  // The image, as `linux --environment` names one.
  std::string image;

  // The command, which the arguments the tool is opened with follow, within a launch entry's
  // bounds.
  std::vector<std::string> command;

  // The sandbox profile the host's commands that its programs run have, if the person lets it run
  // any, or empty for none: kInspectProfile, the only one a bundle may ask for. See
  // services/vms.md#desktop-commands-in-linux.
  std::string desktop;

  bool operator==(const LinuxTool &) const = default;
};

// The profile a Linux tool's `desktop` names, and the use a person's answer about it is kept as,
// which no manifest declares.
inline constexpr std::string_view kInspectProfile = "Inspect";
inline constexpr std::string_view kInspectUse = "vms:inspect";

// Parses one manifest. False, with `error` set to the reason, if it is invalid.
//
// The text is a bounded payload, so boot archive entries and files mapped from the system volume
// use the same parser without appending a terminator.
//
// An undefined key is an error rather than ignored: a misspelled attribute that is silently skipped
// leaves a service running with an unchosen default, and the point of declaring permissions is that
// they are visible.
bool parseManifest(std::string_view text, Declaration &declaration, std::string &error);

// Parses one manifest's `application` section into `application`, which is left empty when the
// manifest has none. False, with `error` set to the reason, if the text is not JSON or the section
// is invalid; the rest of the manifest is parseManifest's to check. As strict as parseManifest: an
// unknown key, a wrong type, an empty or repeated name, or a bound exceeded is an error. A type
// `opens` names is checked only as a name, since the registry is the desktop's to read.
bool parseApplication(std::string_view text, Application &application, std::string &error);

// Parses one manifest's `media` section into `media`, which is left empty when the manifest has
// none. False, with `error` set to the reason, if the text is not JSON or the section is invalid:
// an unknown key, a list that is not of strings, an empty, repeated or overlong name, or more than
// Media::kMaximumClaims of either.
bool parseMedia(std::string_view text, Media &media, std::string &error);

// Parses one manifest's `tunnel` section into `tunnel`, which is left empty when the manifest has
// none. False, with `error` set to the reason, if the text is not JSON or the section is invalid:
// an unknown key, or arguments that a launch entry could not have.
bool parseTunnel(std::string_view text, Tunnel &tunnel, std::string &error);

// Parses one manifest's `linux` section into `tool`, which is left empty when the manifest has
// none. False, with `error` set to the reason, if the text is not JSON or the section is invalid:
// an unknown key, no image or command, an image fetched without encryption, a command a launch
// entry could not have as arguments, or another profile than kInspectProfile.
bool parseLinuxTool(std::string_view text, LinuxTool &tool, std::string &error);

// Whether a manifest with a `linux` section declares only what a Linux guest can be given, and
// nothing that takes a program of the bundle's own: no other `uses`, `jit`, files or URLs it opens,
// single instance, media or tunnel. False, with `error` saying what, otherwise.
bool checkLinuxTool(const Declaration &declaration, const Application &application,
                    const Media &media, const Tunnel &tunnel, std::string &error);

// The `uses` entry that lets a program provide a tunnel, which a bundle with a `tunnel` section
// needs. See services/network.md#tunnels.
inline constexpr std::string_view kTunnelUse = "network:tunnel";

// The one that lets a program's status interrupt a person, as an incoming call's does. See
// services/status.md#who-may-interrupt.
inline constexpr std::string_view kInterruptUse = "windows:interrupt";

// The name people know an application by: its `application` section's `name`, else its first
// launch entry's, else `program`, its program's own.
std::string shownName(const Application &application, std::string_view program);

// Whether an application declaring a single instance also declares `open`, which claiming the
// instance takes (services/open.md#single-instances); false, with `error` saying so, otherwise.
bool checkInstances(const Declaration &declaration, const Application &application,
                    std::string &error);

// A launch entry an application keeps for itself through the Open service rather than declaring in
// its manifest, as a browser keeps one for each web application installed in it. The Policy
// service keeps them, and the application catalog lists them beside the entries manifests declare
// (services/open.md#kept-entries).
struct KeptEntry {
  // The most one application keeps, and the longest id.
  static constexpr size_t kPerApplication = 64;
  static constexpr size_t kMaximumId = 128;

  // The application it opens, as the Loader names it to its services: a system program by its
  // name, an installed bundle by its program's path. An entry only ever opens the application that
  // kept it.
  std::string application;

  // The application's own name for it, which it is kept, replaced and forgotten by.
  std::string id;

  // The row, within a manifest entry's bounds. Its `icon`, when not empty, names the icon set the
  // Policy service keeps beside the entries, which holds the entry's icon under
  // applications::kKeptIcon (user-include/applications/catalog.h).
  LaunchEntry launch;

  // The media types and URL schemes it opens, as a manifest's `opens` declares them, without
  // `related`: the Open service may open files and URLs with the entry, after every application
  // that declares them (services/open.md#kept-entries).
  Opens opens;

  bool operator==(const KeptEntry &) const = default;
};

// Whether `entry` is one an application may keep, `application` aside, which its keeper checks: an
// id without control characters, a launch entry within a manifest's bounds, an icon named as an
// icon set is, and what it opens written and bounded as a manifest's `opens` is, with no `related`.
// False, with `error` set to the reason, otherwise.
bool checkKeptEntry(const KeptEntry &entry, std::string &error);

// The kept entries in `text`, as formatKeptEntries writes them: `{"entries": [...]}`, each an
// object of `application`, `id` and `launch`, a launch entry as a manifest writes one, and `opens`
// where it opens anything, as a manifest's `opens` writes it. One that is
// malformed is left out, with a sentence in `problems` saying why. False if `text` is not that
// shape at all.
bool parseKeptEntries(std::string_view text, std::vector<KeptEntry> &entries,
                      std::vector<std::string> &problems);
std::string formatKeptEntries(const std::vector<KeptEntry> &entries);

// Adds a parsed declaration to the set the Loader will use. A program has one declaration and a
// service name has one provider; refusing conflicts makes a program's authority independent of
// which of its names was opened first. False leaves `declarations` unchanged and describes the
// conflict in `error`.
bool addDeclaration(Declaration declaration, std::vector<Declaration> &declarations,
                    std::string &error);

// Whether a program declaring `uses` may open `service`, either through kBaseline or a `uses`
// entry. When it may, `scopes` receives the scope of every `service:scope` entry, in declared
// order, and is otherwise left empty.
bool grants(const std::vector<std::string> &uses, std::string_view service,
            std::vector<std::string> &scopes);

// The scope of `loader` that has a program pass on its launcher's authority rather than its own:
// see authorityOf.
inline constexpr std::string_view kDelegateScope = "delegate";

// The scope of `loader` that lets a program ask a launch be bounded by the authority it was started
// with rather than its own, as Terminal runs its shell under a profile. See
// library/loader.md#profile-launches.
inline constexpr std::string_view kProfileScope = "profile";

// The scope of `loader` that lets a program open programs as themselves and widen a running
// program's file view, which the Open service holds. See library/loader.md#opened-programs.
inline constexpr std::string_view kOpenScope = "open";

// The scope of `loader` that lets a program ask any program the Loader started, other than an
// essential one, for attention or end it, as `kill` and Activity do. Full access carries it. See
// library/loader.md#ending-a-chosen-program.
inline constexpr std::string_view kSignalScope = "signal";

// The scope of `loader` that lets a program start one that acts for the Linux component, which
// VmManager holds for its worker. See library/loader.md#linux.
inline constexpr std::string_view kLinuxScope = "linux";

// The scope of `loader` that lets a program start one in a remote session, which the SSH server
// holds. See library/loader.md#remote-sessions.
inline constexpr std::string_view kRemoteScope = "remote";

// Whether `service` is one that no program in a remote session reaches, whatever it declares: the
// cameras and the microphones, which are for whoever is at the computer.
constexpr bool withheldRemotely(std::string_view service) {
  return (service == "camera") || (service == "microphone") || (service == "microphone.control");
}

// The most paths one Loader.share names. See library/loader.md#sharing-files.
inline constexpr size_t kMaximumShared = 64;

// What full access has, as `uses` entries: the person's own authority, what any program they run
// may do on a system without sandboxes, rather than the system's. It opens the services a person's
// programs use, reaches the network, uses the person's keys, keeps secrets and keys of its own,
// reads and sets the log, draws on the GPU, uses the cameras and microphones, talks to applications
// through their sockets, puts items on the bar, ends other programs as it would elsewhere and
// proposes changes to settings, and passes on what it was started with (`loader:delegate`,
// `loader:profile`). A launch from full access gives a program what its declaration and this list
// both name, so a terminal cannot start a system program with the system's privileges: the
// partition layer, file systems and drivers, the trusted path, policy, opening programs as
// themselves, presenting on the display or driving other windows. A service or scope added later is
// the system's until it is added here. See library/loader.md#bounded-launches.
inline constexpr std::string_view kFullAccess[] = {"logger",
                                                   "vfs",
                                                   "loader",
                                                   "time",
                                                   "audio",
                                                   "bluetooth",
                                                   "bluetooth.passkeys",
                                                   "camera",
                                                   "microphone",
                                                   "microphone.control",
                                                   "crashreporter",
                                                   "devices",
                                                   "keys",
                                                   "vms",
                                                   "vms.docker",
                                                   "vms.guests",
                                                   "media",
                                                   "network",
                                                   "open",
                                                   "power",
                                                   "power.status",
                                                   "smb",
                                                   "sockets:dev",
                                                   "stats",
                                                   "windows",
                                                   "wireless",
                                                   "devices:gpu",
                                                   "devices:hid",
                                                   "keys:manage",
                                                   "keys:ntlm",
                                                   "keys:own",
                                                   "keys:password",
                                                   "keys:secret",
                                                   "keys:ssh",
                                                   "loader:delegate",
                                                   "loader:profile",
                                                   "loader:signal",
                                                   "logger:levels",
                                                   "logger:read",
                                                   "network:internet",
                                                   "network:local",
                                                   "policy:propose",
                                                   "windows:bar",
                                                   "windows:interrupt",
                                                   "lock"};

// Whether the scope `held` gives everything `scope` does: the same scope, or one below it, written
// after a slash, as `ssh` holds `ssh/github`. Inline, since providers apply the same rule to the
// scopes they are given. See library/loader.md#declared-use.
inline bool holdsScope(std::string_view held, std::string_view scope) {
  return scope.starts_with(held) && ((scope.size() == held.size()) || (scope[held.size()] == '/'));
}

// What a running program may open and do, fixed when it starts: its declaration's bounded by its
// launcher's authority, or less for a restricted launch. Also what bounds the programs it launches
// in turn. See library/loader.md#declared-use and #bounded-launches.
struct Permissions {
  // Entries as a manifest's `uses` writes them.
  std::vector<std::string> uses;

  // Whether `uses` is all there is, so that a baseline service is granted only where it is named.
  // Set by a restricted launch and for everything started under one.
  bool restricted = false;

  // Whether it may make executable memory. See library/loader.md#executable-memory.
  bool jit = false;

  // Full access: the person's authority, the uses kFullAccess lists and executable memory, which
  // `uses` and `restricted` then do not narrow; `files` still does. A program with a manifest
  // started under it has what of its declaration kFullAccess names. See fullAccess.
  bool full = false;

  // What of the namespace it sees through `vfs`: all of it unless a restricted launch narrowed it.
  // Manifests declare none. See services/files.md#file-views.
  filesystem::FileView files;

  // In a restricted launch's request only: entries it has if the declaration and the launcher both
  // allow them, which narrow moves into `uses`. See library/loader.md#restricted-launch.
  std::vector<std::string> optional;

  // The most memory, in bytes, it may own, zero for no ceiling. Set by a restricted launch and
  // kept, or lowered, for everything started under one. See library/loader.md#restricted-launch.
  uint64_t memory = 0;

  // In a restricted launch's request only: the program has what of the request the declaration and
  // the launcher both allow, rather than the launch failing for what they do not. See
  // library/loader.md#restricted-launch.
  bool bounds = false;

  bool operator==(const Permissions &) const = default;
};

// The person's authority: that of a program without a manifest that the Loader starts or opens, as
// a Terminal's shell is, and of whatever such a program launches. See
// library/loader.md#bounded-launches.
Permissions fullAccess();

// The permissions a declaration gives a program started with full access.
Permissions permissionsOf(const Declaration &declaration);

// grants() for permissions: as above, except that a restricted set has no implicit baseline and
// full access grants what kFullAccess names.
bool allows(const Permissions &permissions, std::string_view service,
            std::vector<std::string> &scopes);

// Whether everything the `uses` entry `entry` allows, `permissions` allows too: a service it may
// open, a scope it is given for that service, or a wildcard within one of its own.
bool covers(const Permissions &permissions, std::string_view entry);

// What both sets allow, restricted if either is, with the lower memory ceiling.
Permissions intersect(const Permissions &first, const Permissions &second);

// Whether a restriction's `uses` and `optional` are well formed: as parseManifest checks `uses`,
// except that the baseline services are named rather than refused, and no entry may be in both.
// False, with `error` saying which entry is not.
bool checkRestriction(const Permissions &requested, std::string &error);

// The permissions a program starts with, given those it is `declared` (permissionsOf its
// declaration, or fullAccess for a program without one), the `requested` restriction its launch
// carried, if any, and its launcher's authority `ceiling`, null for none, which only the Loader's
// own starts and opened programs have: a program a program launches is always bounded by its
// launcher, full access included.
//
// Without a request, the declaration bounded by the ceiling. With one, exactly what it asks for,
// which must pass checkRestriction and be within both the declaration and the ceiling, with those
// of its `optional` entries that are within both. False, with
// `error` saying which entry was not, otherwise: a restricted launch that cannot have what it asked
// for fails rather than running with something else, unless the request only `bounds` the program,
// which then has what all of them allow. A request whose files are the full view
// asks for none, and keeps the view of the declaration and ceiling. A request's
// `files.temporary` names a private /tmp to make inside the one the bound sees.
// Its memory ceiling is the lower of the request's and the bound's.
bool narrow(const Permissions &declared, const Permissions *requested, const Permissions *ceiling,
            Permissions &result, std::string &error);

// What bounds the programs launched by a program started with `permissions` under `ceiling`, null
// for none. Its permissions, unless they give it `loader:delegate`: then the ceiling, or full
// access with none, so
// that a launcher the desktop or a terminal starts programs through passes on the authority it was
// started with rather than what it uses itself. See library/loader.md#bounded-launches.
Permissions authorityOf(const Permissions &permissions, const Permissions *ceiling);

// Whether a program `declared` as it is opens windows of its own, so that it is not a command-line
// program: whether it declares `windows`, with a scope or without. `windows:automate` alone, which
// is for other programs' windows, does not say so, and nor does having no declaration.
bool opensWindows(const Permissions &declared);

// Where an opened program keeps what it remembers, which it may write: /User/State/<program>. See
// library/settings.md#program-state.
std::string dataDirectory(std::string_view program);

// Where bundles are installed: /User/Apps, which no file view lets be written. See
// library/loader.md#installed-bundles.
inline constexpr std::string_view kInstalledBundles = "/User/Apps";

// Whether the bundle whose directory is `bundle` is where an installed one is: directly in
// kInstalledBundles, named by a path without `.` or `..`. Being installed also takes a
// Manifest.json and a name no program of the system's has, which only a reader of the namespace can
// tell (library/loader.md#installed-bundles). Only an installed bundle is opened as an application
// of its own; any other is opened as a full-access terminal would run it.
bool installedBundle(std::string_view bundle);

// Whether `program` is the path an installed bundle's program has, named as its directory is.
bool installedProgram(std::string_view program);

// What a person approved of an installed application's declaration on its review sheet, which an
// opened launch of it carries: the `uses` entries asked about (see bundleUse) and the folders of
// its `files`, each written or only read. See security.md#the-review-sheet.
struct Approval {
  std::vector<std::string> uses;
  std::vector<filesystem::FileGrant> files;

  bool operator==(const Approval &) const = default;
};

// `declaration` narrowed to what `approval` approves: of the `uses` entries a person is asked
// about, those it names, and the folders it names, only read where it approves only reading. Every
// other entry, `jit` and the rest of the declaration are left as they are.
Declaration approved(Declaration declaration, const Approval &approval);

// The file view a program opened as itself starts with: the whole namespace for a program without a
// declaration, which has its launcher's authority and so the Open service's, for one declaring
// `"files": "all"`, and for one that is not an `application` of its own, as a bundle that is not
// installed is not, which whatever can write it controls, so that it sees what it would from a
// terminal. Otherwise the system volume, /etc, the settings and the user's fonts to read, /dev and
// its data directory to write, its bundle's directory to read for a program in one at `bundle`,
// what its declaration's `files` adds, and a private /tmp of its own. See
// library/loader.md#opened-programs.
filesystem::FileView openedView(const Declaration *declaration, std::string_view program,
                                std::string_view bundle, bool application);

// How a bundle's `uses` entry is treated. See library/loader.md#what-a-bundle-may-use.
enum class BundleUse : uint8_t {
  // Only the system's manifests grant it.
  kRefused,

  // An installed application has it as declared, without a person being asked: what stays within
  // the application, such as its windows and its sound, and what asks the person at the moment of
  // use, such as a file dialog or the first use of a key.
  kGiven,

  // An installed application has it only if a person approved it on its review sheet: what
  // reaches past the application and the computer's own programs, to the internet, the local
  // network, Wi-Fi, input devices or other programs' traffic.
  kAsked,
};
BundleUse bundleUse(std::string_view entry);

// Checks a declaration read from a bundle's Manifest.json rather than the system's catalog, for the
// bundle directory named `bundle`. A bundle declares what it uses, whether it compiles code (`jit`)
// and what it sees when opened (`files`) and nothing else, names itself, uses only what bundleUse
// does not refuse, names no other application's socket, does not ask for the whole namespace when
// opened, and names no folder that no program may be given (filesystem::view::withheld). False,
// with `error` set, if it breaks any of those rules. See library/loader.md#application-bundles.
bool checkBundleDeclaration(const Declaration &declaration, std::string_view bundle,
                            std::string &error);
} // namespace desktop::loader
