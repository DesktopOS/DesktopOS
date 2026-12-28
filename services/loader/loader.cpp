/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Loader
 *   Desktop Loader
 **********************************************************/
#include "dynamic.h"
#include "failures.h"
#include "image.h"
#include "interpreter.h"
#include "manifest.h"
#include "reading.h"

#include <algorithm>
#include <applications/identity.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/clock.h>
#include <base/commandline.h>
#include <base/error.h>
#include <base/event.h>
#include <base/exception.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/module.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/suspend.h>
#include <base/system.h>
#include <base/system/attention.h>
#include <base/system/exception.h>
#include <base/system/object.h>
#include <base/system/system.h>
#include <base/system/trace.h>
#include <base/thread.h>
#include <base/timer.h>
#include <base/trace.h>
#include <base/vfs.h>
#include <base/vmar.h>
#include <crashreporter.rpc.h>
#include <desktop/types.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/mode.h>
#include <filesystem/name.h>
#include <loader.rpc.h>
#include <logger.capnp.h>
#include <logger.rpc.h>
#include <map>
#include <memory>
#include <optional>
#include <power.rpc.h>
#include <service_registry.rpc.h>
#include <settings/archived.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// First user-mode process, started by the kernel's static ELF loader.
// Builds subsequent processes through syscalls and serves launch requests over RPC.
// See library/loader.md.
namespace desktop::loader {
namespace {

using desktop::SystemCallError;

// Where the system's programs are: the applications, the command-line programs and helpers, which
// are no applications of their own (Session::kept), and the services. See library/loader.md.
constexpr std::string_view kAppsDirectory = "/Desktop/Apps";
constexpr std::string_view kToolsDirectory = "/Desktop/Tools";
constexpr std::string_view kServicesDirectory = "/Desktop/Services";

// The system install, whose programs use only its own libraries. A program anywhere else is in a
// bundle; see library/loader.md.
constexpr std::string_view kSystemRoot = "/Desktop/";

constexpr std::string_view kManifestDirectory = "/Desktop/Manifests";
constexpr std::string_view kBootConfiguration = desktop::settings::archived::kBootDomain;

// Where a program's libraries are, relative to the directory tree it was found in. The archive and
// volumes use the same layout, so one rule serves both.
constexpr std::string_view kLibrariesDirectory = "/Desktop/Libraries";

// The namespace, used to reach programs on a volume. Opened through the loader's own service
// registry, so there is no bootstrap problem, only an ordering constraint: everything needed to
// mount a volume comes from the archive.
constexpr const char *kNamespaceService = "vfs";

// The device directory. The loader uses it for a single rescan call: after mounting the system
// volume, it is the only program that knows drivers can now be read from it.
constexpr const char *kDeviceService = "devices";

// The Logger, asked to keep the log at the path named by keeplog=. Asked as soon as the system
// volume is mounted, before the drivers it adds and before the initial program, so a machine that
// stops during either leaves a record when the target volume is already mounted, and asked again
// just before the initial program if that failed, as it does on a locked user volume. See
// services/output.md.
constexpr const char *kLoggerService = "logger";

// How many of the programs that launched a program Provider.connect names
// (service_registry.capnp): a deeper chain is a shell's shell's shell, whose oldest launchers
// say nothing a nearer one does not.
constexpr size_t kMaximumLaunchers = 16;

// The crash reporter, given each unhandled exception of a process its launcher gave no crash
// handler for, once it is running. See services/crashreporter.md.
constexpr const char *kCrashReporterService = "crashreporter";

// What stops the machine in order: asked to restart it when an essential service ends. See
// LoaderService::restartMachine.
constexpr const char *kPowerService = "power";

// How long the ordered restart may take before the Loader restarts the machine itself. Power's
// sequence waits five seconds for apps and then flushes every volume; one of its steps that never
// answers would otherwise leave the machine running without the service it cannot run without.
constexpr auto kOrderedRestartDeadline = std::chrono::seconds(30);

// What runs a command-line program in a window of its own; see StartOptions::terminal.
constexpr std::string_view kTerminalProgram = "Terminal";

// The name of a bundle's private libraries directory, beside its program. The same name as the
// last component of kLibrariesDirectory.
constexpr std::string_view kLibrariesName = "Libraries";

// The manifest a bundle may carry beside its program, declaring what it uses. See
// library/loader.md#bundles.
constexpr std::string_view kBundleManifestName = "Manifest.json";

// How far above a program bundleContaining looks for the bundle it is in.
constexpr int kBundleDepth = 4;

constexpr size_t kPageSize = 0x1000;

// How long endPrograms waits after terminating a program for its reaper to free the memory.
// Termination does not wait, and a caller about to flush volumes wants nothing still mapped.
constexpr uint64_t kTerminationSettleMilliseconds = 2000;

// The trace category for the loader's spans.
constexpr auto kTrace = desktop::TraceCategory::kLoader;

// Logs which phase a failure came from, and rethrows.
//
// The object wrappers report what went wrong (an errno mapped back to the kernel's exception) but
// not where, and for a loader both matter: "out of bounds" means different things when reserving an
// image and when handing over a stack.
//
// Used at one level only, in buildProcess below. Format failures deeper down already name the
// object and segment, so one more line naming the phase is enough. A file being written is no
// fault of the loader's, and startWith says so.
template <typename Work> auto phase(const char *name, Work work) {
  try {
    return work();
  } catch (const desktop::BusyException &) {
    throw;
  } catch (const std::exception &thrown) {
    desktop::base::logError("%s failed: %s.", name, thrown.what());
    throw;
  }
}

// The boot archive, mapped for reading, and the pageset backing it. The mapping is used to read
// headers, and segments are mapped from the pageset into the processes being built.
//
// The reservation holds the mapping, and it is never released, since the loader always needs the
// archive.
struct Archive {
  desktop::base::Pageset pageset;
  desktop::base::Vmar vmar;
  const void *base = nullptr;
  size_t size = 0;
  desktop::BootArchive reader;
};

Archive mapArchive() {
  Archive archive;

  archive.pageset = desktop::base::Pageset::bootArchive();
  auto extent = archive.pageset.size();

  archive.vmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
  archive.base = reinterpret_cast<const void *>(
      archive.vmar.map(archive.pageset, extent, desktop::MemoryPermissions::kRead,
                       desktop::MemoryCache::kWriteBack, 0, archive.vmar.start()));
  archive.size = extent;
  archive.reader = desktop::BootArchive(archive.base, archive.size);
  if (!archive.reader) {
    desktop::base::logError("Cannot read the boot archive: %s.",
                            desktop::bootArchiveStatusMessage(archive.reader.status()));
    throw desktop::InvalidFormatException();
  }

  desktop::base::logDebug("The boot archive is %llu bytes, mapped at %p.",
                          static_cast<unsigned long long>(extent), archive.base);

  return archive;
}

// The command line words the loader interprets. `log` and `trace` distinguish absent from empty:
// `trace=` means trace nothing, overriding an install whose system.boot settings trace everything.
struct BootRequest {
  std::optional<std::string> log;
  std::optional<std::string> trace;
  std::optional<std::string> keepLog;
};

BootRequest parseCommandLine(std::string_view line) {
  BootRequest request;
  request.log = desktop::base::commandLineOption(line, "log");
  request.trace = desktop::base::commandLineOption(line, "trace");
  request.keepLog = desktop::base::commandLineOption(line, "keeplog");
  return request;
}

// What the loader starts once the system volume is mounted.
//
// A setting rather than a constant, since it belongs to the install, not the loader. Read from the
// archive's copy of the system.boot schema. The namespace mounts only the system volume whose seal
// the same build recorded in the archive, so the volume's copy is the same file, the answer is the
// same on both sides of the handover, and the name can be resolved against the install.
struct BootConfiguration {
  std::string initialProgram;
  std::vector<std::string> environment;

  // Trace categories, in base::traceParseCategories syntax. Applied to the loader and passed to
  // every process it builds, so one key reaches every process.
  std::string traceCategories;
};

bool readBootConfiguration(const Archive &archive, BootConfiguration &into) {
  desktop::BootArchive::File configuration;
  if (!archive.reader.find(kBootConfiguration, configuration)) {
    desktop::base::logError("The boot archive has no %.*s.",
                            static_cast<int>(kBootConfiguration.size()), kBootConfiguration.data());
    return false;
  }

  boost::json::object settings;
  std::string error;
  if (!desktop::settings::archived::defaults(
          {static_cast<const char *>(configuration.data), configuration.size}, settings, error)) {
    desktop::base::logError("%.*s is not a settings schema: %s.",
                            static_cast<int>(kBootConfiguration.size()), kBootConfiguration.data(),
                            error.c_str());
    return false;
  }

  auto named = settings.if_contains("initialProgram");
  if (!named || !named->is_string() || named->get_string().empty()) {
    desktop::base::logError("%.*s does not name an initialProgram.",
                            static_cast<int>(kBootConfiguration.size()), kBootConfiguration.data());
    return false;
  }

  into.initialProgram = named->get_string().c_str();

  // Optional string: absent, empty and "none" all mean nothing is traced.
  if (auto *requested = settings.if_contains("traceCategories")) {
    if (auto *text = requested->if_string()) {
      into.traceCategories = text->c_str();
    }
  }

  // The initial environment, which is optional: a program that gets everything through its handles
  // needs none, while a shell needs its command path, home and terminal. Absent and empty are
  // equivalent.
  auto listed = settings.if_contains("initialEnvironment");
  if (!listed) {
    return true;
  }

  auto entries = listed->if_array();
  if (!entries) {
    desktop::base::logError("%.*s has an initialEnvironment that is not a list.",
                            static_cast<int>(kBootConfiguration.size()), kBootConfiguration.data());
    return false;
  }

  for (const auto &entry : *entries) {
    auto value = entry.if_string();
    if (!value) {
      desktop::base::logError("%.*s has an initialEnvironment entry that is not a string.",
                              static_cast<int>(kBootConfiguration.size()),
                              kBootConfiguration.data());
      return false;
    }

    into.environment.emplace_back(value->c_str());
  }

  return true;
}

// Whether a namespace path names a file on the sealed system volume, which can never change: under
// /Desktop, with no . or .. component that could lead out of it. A file the Loader cannot be sure
// of counts as one that can change, whose image goes with the last process using it.
bool sealedPath(std::string_view path) {
  constexpr std::string_view kSealed = "/Desktop/";
  if (!path.starts_with(kSealed)) {
    return false;
  }

  for (size_t at = 1; at <= path.size();) {
    auto end = std::min(path.find('/', at), path.size());
    auto component = path.substr(at, end - at);
    if ((component == ".") || (component == "..")) {
      return false;
    }
    at = end + 1;
  }
  return true;
}

// Image source backed by one mapping of the boot archive. Graph objects share its
// pageset; file lookup uses the archive's entry table.
class ArchiveSource : public loader::Source {
public:
  ArchiveSource(const Archive &archive, std::string_view directory)
      : archive_(archive), directory_(directory) {}

  bool find(const std::string &name, loader::Located &into) const override {
    if (!archive_.reader.findIn(directory_, name, into.payload)) {
      return false;
    }

    into.pages = archive_.pageset;
    into.sealed = true;
    return true;
  }

  const char *describe() const override { return "The boot archive"; }

private:
  const Archive &archive_;
  std::string_view directory_;
};

// One namespace image, mapped for reading.
//
// Held by pointer where there are several, because a Located handed out refers to its pageset.
struct MappedImage {
  std::string name;
  loader::Payload payload;
  desktop::base::Pageset pages;
  loader::FileMapping mapping;

  // The file's permission bits, and whether mapping failed because its owner may not read it. A
  // program needs its owner's execute bit as well (services/files.md#permissions).
  uint16_t mode = 0;
  bool unreadable = false;
};

// Maps one image with File.map. The returned pageset holds the file system's pages for that file,
// so this mapping and the process's read-execute segments share the same pages. Nothing is copied,
// and nothing is read until relocation or execution touches it.
desktop::base::Async<bool> mapImage(desktop::base::Executor &executor,
                                    desktop::base::Channel channel, MappedImage &into);

// A single namespace file, standing in for the install's library directory while an object opened
// by path is bound.
//
// The path resolves to the given file, and every other name (each DT_NEEDED beneath it) resolves
// from the library directory, since a shared object's dependencies are sonames however it was
// named. describe() returns the library directory's name for the same reason: the path itself
// cannot fail to resolve, so a missing name is always a soname.
class PathSource : public loader::Source {
public:
  PathSource(const std::string &path, const MappedImage &file, const loader::Source &libraries)
      : path_(path), file_(file), libraries_(libraries) {}

  bool find(const std::string &name, loader::Located &into) const override {
    if (name != path_) {
      return libraries_.find(name, into);
    }

    into.payload = file_.payload;
    into.pages = file_.pages;
    into.sealed = sealedPath(path_);
    return true;
  }

  const char *describe() const override { return libraries_.describe(); }

private:
  const std::string &path_;
  const MappedImage &file_;
  const loader::Source &libraries_;
};

// A namespace directory as a source of images.
//
// Every file in the directory is opened and mapped before a graph is resolved, since resolution is
// synchronous and each namespace lookup is a message per component. A libraries directory holds
// only a few files, and file mappings are demand paged, so unread pages cost nothing.
class NamespaceSource : public loader::Source {
public:
  bool find(const std::string &name, loader::Located &into) const override {
    for (const auto &file : files_) {
      if (desktop::filesystem::sameName(file->name, name)) {
        into.payload = file->payload;
        into.pages = file->pages;
        into.sealed = sealedPath(where_);
        return true;
      }
    }

    return false;
  }

  const char *describe() const override { return where_.c_str(); }

  // Opens and maps every file in `directory`. False if the directory could not be listed; a file
  // that fails to map is reported and skipped, so one bad file does not hide the rest of the
  // libraries.
  desktop::base::Async<bool> fill(desktop::base::Executor &executor,
                                  desktop::rpc::Directory::Client &directory, std::string where);

private:
  std::string where_;
  std::vector<std::unique_ptr<MappedImage>> files_;
};

// A bundle's private libraries ahead of the system's: the source for a program outside /Desktop.
//
// A soname in both binds to the bundle's copy, for every object in the process, system libraries
// included, since a process has one copy of each name. That is how a patched system library is
// tried with one application; it is also how a stale one breaks that application, so it is logged.
// A bundle with no Libraries directory has no source of its own and finds everything in the
// system's.
class BundleSource : public loader::Source {
public:
  BundleSource(std::shared_ptr<const loader::Source> bundle,
               std::shared_ptr<const loader::Source> system, std::string where)
      : bundle_(std::move(bundle)), system_(std::move(system)), where_(std::move(where)) {}

  bool find(const std::string &name, loader::Located &into) const override {
    if (bundle_ && bundle_->find(name, into)) {
      if (loader::Located shadowed; system_->find(name, shadowed)) {
        desktop::base::logInfo("%s/%s is used in place of the system's.", bundle_->describe(),
                               name.c_str());
      }
      return true;
    }

    return system_->find(name, into);
  }

  const char *describe() const override { return where_.c_str(); }

private:
  std::shared_ptr<const loader::Source> bundle_;
  std::shared_ptr<const loader::Source> system_;
  std::string where_;
};

// Asks the file system to read a large program's code into the file's pages in the background
// (File.prefetch), which a program otherwise faults in a window at a time where its calls lead,
// each fault a round trip to the file system and the disk (services/files.md#reading-ahead).
// Only for code segments this large, the size of a browser's rather than an ordinary library's.
constexpr uint64_t kPrefetchSegment = 16 * 1024 * 1024;

void prefetchCode(desktop::rpc::File::Client &file, const loader::Payload &payload) {
  if (payload.size < sizeof(Elf64_Ehdr)) {
    return;
  }

  const auto header = *static_cast<const Elf64_Ehdr *>(payload.data);
  if (memcmp(header.e_ident, ELFMAG, SELFMAG) || (header.e_phentsize != sizeof(Elf64_Phdr)) ||
      (header.e_phoff > payload.size) ||
      (header.e_phnum > (payload.size - header.e_phoff) / sizeof(Elf64_Phdr))) {
    return;
  }

  auto *phdrs = reinterpret_cast<const Elf64_Phdr *>(static_cast<const uint8_t *>(payload.data) +
                                                     header.e_phoff);
  for (size_t index = 0; index < header.e_phnum; ++index) {
    const auto &phdr = phdrs[index];
    if ((phdr.p_type == PT_LOAD) && (phdr.p_flags & PF_X) && (phdr.p_filesz >= kPrefetchSegment)) {
      auto request = file.prefetchRequest();
      request.setOffset(phdr.p_offset);
      request.setLength(phdr.p_filesz);
      (void)request.send();
    }
  }
}

desktop::base::Async<bool> mapImage(desktop::base::Executor &executor,
                                    desktop::base::Channel channel, MappedImage &into) {
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::File::kInterfaceId);
  desktop::rpc::File::Client file(transport);
  transport.start();

  auto placed = co_await file.mapRequest().send();

  // A file its owner may not read is refused, which whoever asked reports.
  if (!placed.ok()) {
    into.unreadable = placed.status() == desktop::SystemCallError::kAccessDenied;
    if (!into.unreadable) {
      desktop::base::logError("Mapping %s failed with %ld.", into.name.c_str(),
                              static_cast<long>(placed.status()));
    }
    co_return false;
  }
  into.mode = placed.results().getMode();

  auto window = placed.results().getOffset();
  auto size = placed.results().getSize();
  auto extent = (window + size + kPageSize - 1) & ~uint64_t{kPageSize - 1};

  try {
    // Mapped from the start of the pageset, not just the file's pages, so a pageset offset is also
    // an offset into this mapping.
    into.pages = desktop::base::Pageset(placed.handles.pages.release());
    into.mapping.map(into.pages, static_cast<size_t>(extent));

    into.payload.data = reinterpret_cast<const void *>(into.mapping.start() + window);
    into.payload.offset = static_cast<size_t>(window);
    into.payload.size = static_cast<size_t>(size);
  } catch (const std::exception &thrown) {
    desktop::base::logError("Mapping %s failed: %s.", into.name.c_str(), thrown.what());
    co_return false;
  }

  if (size >= kPrefetchSegment) {
    prefetchCode(file, into.payload);
    // Whoever loads the file finds out that it cannot be read.
    (void)loader::restoreLostFiles();
  }
  transport.close();
  co_return true;
}

desktop::base::Async<bool> NamespaceSource::fill(desktop::base::Executor &executor,
                                                 desktop::rpc::Directory::Client &directory,
                                                 std::string where) {
  where_ = std::move(where);

  for (uint32_t cursor = 0;;) {
    auto request = directory.listRequest();
    request.setCursor(cursor);

    auto listed = co_await request.send();
    if (!listed.ok()) {
      desktop::base::logError("Listing %s failed with %ld.", where_.c_str(),
                              static_cast<long>(listed.status()));
      co_return false;
    }

    for (auto entry : listed.results().getEntries()) {
      if (entry.getKind() == ::Kind::DIRECTORY) {
        continue;
      }

      std::string name = entry.getName().cStr();

      auto opening = directory.openRequest();
      opening.setName(name.c_str());

      auto opened = co_await opening.send();
      if (!opened.ok()) {
        desktop::base::logError("Opening %s in %s failed with %ld.", name.c_str(), where_.c_str(),
                                static_cast<long>(opened.status()));
        continue;
      }

      auto mapped = std::make_unique<MappedImage>();
      mapped->name = name;
      if (co_await mapImage(executor, opened.handles.file.take(), *mapped)) {
        files_.push_back(std::move(mapped));
      }
    }

    if (!listed.results().getMore()) {
      break;
    }

    cursor = listed.results().getNext();
  }

  co_return true;
}

struct Launched {
  desktop::base::Process process;
  desktop::base::AddressSpace space;
  desktop::base::Vmar stack;

  // Where the program was found -- /Desktop/Apps/Settings, /User/Apps/Doom/Doom -- which the
  // process reads as AT_EXECFN to find what was installed beside it. See library/loader.md.
  std::string path;

  // The address ranges holding the image: one for a static program, or one per object plus the
  // module table for a dynamic one. Objects opened after startup are appended.
  std::vector<desktop::base::Vmar> image;

  // This end of the process's image channel, on which it is given handles to the reservations above
  // that hold its objects; see giveImage.
  desktop::base::Channel imageChannel;

  // The program's own mapping, for a program read from a volume. Kept because the graph below
  // points into it: symbol tables are read from it to bind objects opened later. Null for a program
  // from the archive, whose mapping is permanent.
  std::unique_ptr<MappedImage> program;

  // Where further objects come from: the system's libraries, shared by every process, behind a
  // bundle's own for a program in one. Declared before the graph so it outlives what points into
  // it.
  std::shared_ptr<const loader::Source> libraries;

  // Files openObject was given a path to, which are outside that directory and mapped individually.
  // Kept and declared before the graph for the same reasons as `program`.
  std::vector<std::unique_ptr<MappedImage>> files;

  // Every object in the process, in initialization order, kept while it runs. Objects opened after
  // startup are placed and bound against these, which is what makes dlopen possible.
  std::vector<loader::Object> objects;

  // The graph the objects the process started with were placed as, which the Loader keeps for
  // later launches of the same graph while any process holds it; see loadGraph.
  std::shared_ptr<loader::Graph> graph;

  // Outstanding opens from openObject, keyed by each object's base address. Nothing is unloaded
  // while the process lives, so this only decides which closeObject calls are valid.
  std::map<uint64_t, size_t> opened;

  // The process's supervisor exception channel, created before its first thread, until the
  // session takes it; see LoaderService::supervise and kernel/exceptions.md.
  desktop::base::Channel supervisor;

  // For a launch that asked to start suspended, until launch hands it to the launcher.
  desktop::base::Suspension suspension;

  // Whether it was started for a debugger, whose objects' code is then copy-on-write, those opened
  // later included. See loadGraph in dynamic.h.
  bool debugged = false;
};

// Everything the loader holds for one program it started: the process, its memory, and its
// bootstrap channel with a server reading it.
//
// Stored in a vector of pointers so each session's address is stable. The server loop and the
// reaper both refer to a session for its whole lifetime, and a growing vector would move it.
struct Session {
  // A unique, never-reused identifier for this session. A connection to the Loader interface
  // outlives the session it was opened from (both end with the process, in whichever order their
  // loops wake), so it holds this ID rather than a pointer that could dangle.
  uint64_t id = 0;

  // The kernel's identity of its process, as Stats lists it and `kill` names it, which
  // Loader.signal finds it by.
  uint64_t processId = 0;

  // The program's logical name, copied because the requester is gone long before the program ends.
  // Used to report which program ended and to find an already-running instance on a later open.
  std::string name;

  // What the program is to the services it opens, given them with each connection: the name for a
  // program installed in the system's Apps or Services directory, and the path it was launched from
  // for any other, so a program elsewhere cannot pass for an installed one. See Provider.connect.
  std::string application;

  // Whether it is an application, whose own state services keep under `application`: a program
  // from the system but a tool in /Desktop/Tools, or one in a bundle installed in /User/Apps (see
  // installedApplication), as the Loader starts it or opened, never as another program starts it.
  // Given its services with each connection as Provider.connect's `kept`.
  bool kept = false;

  // What the program declares: its catalog declaration's for a program installed in the system's
  // Apps or Services directory, its Manifest.json's for a bundle, and full access for a program
  // without either, and the `uses` entries of it a person declined on its review sheet. Kept to
  // say why an open was refused.
  loader::Permissions declared;
  std::vector<std::string> declined;

  // What the program may open and whether it may make executable memory, fixed when it starts: its
  // declaration bounded by its launcher's authority, or less for a restricted launch. See
  // library/loader.md#declared-use.
  loader::Permissions permissions;

  // What bounds the programs it launches: its permissions, or its launcher's authority for a
  // program given `loader:delegate`. See library/loader.md#bounded-launches.
  loader::Permissions authority;

  // The application that launched it, named when an open is refused, and its session; empty and
  // zero for the Loader's own starts.
  std::string launcher;
  uint64_t launcherSession = 0;

  // The sessions that launched it, its launcher's first, then that one's launcher and so on, at
  // most kMaximumLaunchers, as Provider.connect gives them; recorded as it starts, so a launcher
  // that has ended since still counts.
  std::vector<uint64_t> launchers;

  // The Linux guest it acts on behalf of, as Loader.actFor said of it or of a program that launched
  // it, or empty for none.
  std::string guest;

  // The remote session it belongs to, as Loader.launch's `remote` said of it or of a program that
  // launched it, or zero.
  uint64_t remote = 0;

  // The authority it was started under, its launcher's, which bounds a profile launch of its; none
  // for full access. See library/loader.md#profile-launches.
  std::optional<loader::Permissions> startedUnder;

  // Whether it was given a view of its own, by an opening, a restricted launch naming its files or
  // a profile launch, rather than seeing what its launcher sees. A widening of its launcher's view
  // reaches it only if not. See Loader.widen.
  bool ownView = false;

  // Whether it runs with no window and no Terminal, as Loader.launch's `background` asks, so that
  // endPrograms asks it to end, which nothing else does.
  bool background = false;

  Launched launched;

  // The server reading the loader's end of the service registry channel, which it owns: requests
  // from the process to the loader. Its target is the loader's implementation bound to this
  // session, so calls arriving here are known to come from this process; declared first, since
  // members are destroyed in reverse order and the server refers to it.
  std::unique_ptr<desktop::rpc::ServiceRegistry::Service> registry;
  std::unique_ptr<desktop::rpc::ServiceRegistry::Server> server;

  // The reverse direction, for a program a manifest declares as a provider: the client that sends
  // connect requests over the loader's end of the channel callers arrive on. Absent for a program
  // that provides nothing.
  std::unique_ptr<desktop::base::rpc::Client> transport;
  std::unique_ptr<desktop::rpc::Provider::Client> provided;

  // Set once the process has ended and its resources are released. Only the two loops remain, and
  // neither can be destroyed until it notices its channel close.
  bool ended = false;

  // Whether its manifest says the machine cannot run on without it, in which case its ending
  // restarts the machine. See LoaderService::serviceEnded.
  bool essential = false;

  // Set when the Loader itself chose to end it, through endPrograms, so its end is neither a
  // failure nor a reason to restart anything.
  bool stopped = false;

  // The program that asked for it to be ended through Loader.signal, if one has, so that its end
  // is not counted as a failure. See LoaderService::serviceEnded.
  std::string endedBy;

  // Where the process's unhandled exceptions go instead of being logged here: a channel its
  // launcher gave launch, or one it gave setCrashHandler. See Loader.launch.
  desktop::base::Channel crashHandler;

  // The process's supervisor channel, which supervise reads. Here rather than in Launched, which
  // the reaper replaces while supervise may still be draining it.
  desktop::base::Channel supervisor;

  // While supervise runs for this session, which refers to it, so sweep keeps it.
  bool supervising = false;
};

// One end of a pipe or pseudoterminal given as a standard stream: the pages and the end's event.
// See user-include/base/pipe.h and user-include/base/pseudoterminal.h.
struct RingEnd {
  desktop::base::Pageset pages;
  desktop::base::Event event;

  bool valid() const { return pages.valid() && event.valid(); }
};

// A handle a launcher gives the new process beyond its streams, and the identifier the process
// takes it by. See Loader.launch's `handles`.
struct StartupHandle {
  uint32_t id = 0;
  desktop::base::OwnedHandle handle;
};

// What a program starts with: what it declares, what it may open, and what bounds the programs it
// launches. See Session.
struct Bounds {
  loader::Permissions declared;
  std::vector<std::string> declined;
  loader::Permissions permissions;
  loader::Permissions authority;
};

// How a launch asks for a program to start, beyond its name and arguments: its initial streams,
// each a channel or a pipe or pseudoterminal end (a process given none has no terminal; see
// services/output.md), the
// other handles it is given, whether it runs in a Terminal of its own, and whether it starts
// suspended for a debugger.
struct StartOptions {
  desktop::base::Channel standardIn;
  desktop::base::Channel standardOut;
  desktop::base::Channel standardError;

  // In stream order: standard input, output and error. Used only for a stream given no channel.
  RingEnd rings[3];

  std::vector<StartupHandle> handles;

  // What a restricted launch asked the program be limited to, and the authority of the program that
  // asked for the launch, which bounds it either way. No ceiling is full access, as the Loader's
  // own starts have. See library/loader.md#bounded-launches.
  std::optional<loader::Permissions> restriction;
  std::optional<loader::Permissions> ceiling;

  // The application that asked for the launch, for the log, and its session; empty and zero for the
  // Loader's own starts.
  std::string launcher;
  uint64_t launcherSession = 0;

  // Set to kAccessDenied when the start fails because the restriction asked for more than the
  // program may have, for a launch to report. Null when nobody asks.
  desktop::SystemCallError *refusal = nullptr;

  // Whether a program given no streams that opens no windows runs in a new Terminal instead, as
  // Loader.launch's `terminal` asks.
  bool terminal = false;

  // Whether its threads are kept from running until the launcher closes the suspension the
  // launch returns, so a debugger can attach before its first instruction. See Loader.launch.
  bool suspended = false;

  // A level below normal a launcher asked for, Loader.launch's `priority`, which a manifest's level
  // above it is lowered to. None when it asked for normal, which leaves a manifest's level alone.
  std::optional<desktop::ProcessPriority> priority;

  // Whether it is opened as itself, as the Open service asks: bounded only by its declaration, with
  // the file view an opened program has and `grants` added. See library/loader.md#opened-programs.
  bool opened = false;
  std::vector<desktop::filesystem::FileGrant> grants;

  // Whether it sees something other than what its launcher sees: Session::ownView.
  bool ownView = false;

  // Whether its launcher, an application of its own (Session::kept), asks for a program with all
  // that a person's opening it gives, as a Terminal does for another. The same program started so
  // is an application of its own too, since what chooses its arguments and environment is itself.
  bool again = false;

  // Whether it runs with no window and no Terminal: Session::background.
  bool background = false;

  // The remote session it is started in, or zero for its launcher's: Session::remote.
  uint64_t remote = 0;

  // For an opened installed application, what a person approved of its declaration, which narrows
  // it. See security.md#the-review-sheet.
  std::optional<loader::Approval> approval;

  // The authority the program is started under, which bounds its profile launches, when that is
  // not its launcher's: for a Terminal an approved application runs in, what was approved.
  std::optional<loader::Permissions> startedUnder;

  // The declaration a program started this way has: `declaration` narrowed by the approval, if
  // there is one, with the `uses` entries that took away in `declined`.
  std::optional<loader::Declaration> approve(std::optional<loader::Declaration> declaration,
                                             std::vector<std::string> &declined) const {
    if (declaration && approval) {
      auto narrowed = loader::approved(*declaration, *approval);
      for (const auto &entry : declaration->uses) {
        if (!std::ranges::contains(narrowed.uses, entry)) {
          declined.push_back(entry);
        }
      }
      declaration = std::move(narrowed);
    }
    return declaration;
  }

  bool any() const {
    return standardIn.valid() || standardOut.valid() || standardError.valid() || rings[0].valid() ||
           rings[1].valid() || rings[2].valid();
  }

  // Whether a program `declared` as it is starts in a Terminal of its own rather than by itself:
  // one that opens no windows. Not one given handles, which its launcher means to go on using with
  // it.
  bool needTerminal(const loader::Permissions &declared) const {
    return terminal && !any() && handles.empty() && !loader::opensWindows(declared);
  }

  // Refuses such a program in a remote session, whose Terminal would open where nobody asked for
  // it. The Open service then gives it a terminal in the session. See
  // services/ssh.md#a-second-terminal.
  bool refuseTerminal() const {
    if (remote && refusal) {
      *refusal = desktop::SystemCallError::kRemote;
    }
    return remote != 0;
  }

  // How the Terminal that a program `declared` as it is runs in is started: under the same
  // launcher. The Terminal starts the program with a profile launch, so for an opened program it is
  // started under the program's declaration, what was approved of it for an installed application,
  // which then bounds the program as its opening would.
  StartOptions forTerminal(const loader::Permissions &declared) const {
    StartOptions wrapper;
    wrapper.ceiling = ceiling;
    wrapper.launcher = launcher;
    wrapper.launcherSession = launcherSession;
    wrapper.refusal = refusal;
    wrapper.opened = opened;
    wrapper.ownView = ownView;
    wrapper.remote = remote;
    if (opened) {
      wrapper.startedUnder = declared;
    }
    return wrapper;
  }

  // The permissions and authority a program `declared` as `name` starts with, given this launch's
  // restriction and ceiling. False, with `refusal` set and the reason logged, when the restriction
  // asks for more.
  bool permissionsFor(const std::string &name, const loader::Permissions &declared,
                      Bounds &result) const {
    std::string error;
    const auto *bound = ceiling ? &*ceiling : nullptr;
    result.declared = declared;
    if (loader::narrow(declared, restriction ? &*restriction : nullptr, bound, result.permissions,
                       error)) {
      result.authority = loader::authorityOf(result.permissions, bound);
      return true;
    }

    desktop::base::logWarning("A restricted launch of %s was refused: %s.", name.c_str(),
                              error.c_str());
    if (refusal) {
      *refusal = desktop::SystemCallError::kAccessDenied;
    }
    return false;
  }

  // For an opened program, the file view it sees in place of its launcher's, given its declaration
  // (null for none), its declared name, its bundle's directory (empty outside one) and whether it
  // is an application of its own, and what that bounds. Its authority is recomputed, since the view
  // is part of it. See library/loader.md#opened-programs.
  void openAs(const loader::Declaration *declaration, std::string_view program,
              std::string_view bundle, bool application, Bounds &bounds) const {
    if (!opened) {
      return;
    }
    bounds.permissions.files = desktop::filesystem::view::widen(
        loader::openedView(declaration, program, bundle, application), grants);
    bounds.authority = loader::authorityOf(bounds.permissions, nullptr);
  }
};

// The arguments that start `program` in a Terminal of its own, given the arguments it was asked to
// start with. Terminal names the program by its first argument, so `program` replaces that one.
std::vector<std::string> terminalArguments(std::string program,
                                           const std::vector<std::string> &arguments) {
  std::vector<std::string> wrapped{std::string(kTerminalProgram), "--hold", std::move(program)};
  if (!arguments.empty()) {
    wrapped.insert(wrapped.end(), arguments.begin() + 1, arguments.end());
  }
  return wrapped;
}

// What a manifest grants at launch: for a service, System rights, a priority and the essential mark
// the Loader sets with its own System handle, which a program started by name never gets; and for
// any program, whether it may make executable memory (`jit`).
struct Grants {
  desktop::SystemRights system = desktop::SystemRights::kNone;
  desktop::ProcessPriority priority = desktop::ProcessPriority::kNormal;
  bool jit = false;

  // A service's `essential` key, which the Loader marks with its own System handle so the
  // out-of-memory sweep passes the process over. See library/loader.md#when-a-service-ends.
  bool essential = false;

  // The most memory, in bytes, it may own, zero for no ceiling. See
  // library/loader.md#restricted-launch.
  uint64_t memory = 0;
};

// Gives the process handles to `count` of its image's reservations from `first`, so that its
// mprotect reaches its own data (see kAuxImage in base/module.h and
// library/loader.md#protecting-the-image). They read and write only, never execute, even for a
// program with `jit`: what a reservation the Loader placed holds is code it placed, or data its
// relocations point at.
//
// Without them only the process's mprotect of its image fails, so a failure is logged rather than
// failing the launch or the open.
void giveImage(Launched &launched, size_t first, size_t count) {
  constexpr auto kBatch = desktop::base::kMaxImageReservations;
  constexpr auto kRights =
      desktop::VmarRights::kRead | desktop::VmarRights::kWrite | desktop::VmarRights::kTransfer;

  try {
    for (size_t done = 0; done < count;) {
      auto batch = std::min(count - done, kBatch);

      desktop::base::ImageReservation given[kBatch];
      desktop::Handle handles[kBatch];
      std::vector<desktop::base::Vmar> duplicates;
      for (size_t index = 0; index < batch; ++index) {
        const auto &reservation = launched.image[first + done + index];
        duplicates.push_back(reservation.duplicate(kRights));
        given[index] = {reservation.start(), reservation.size()};
        handles[index] = duplicates.back().handle();
      }

      launched.imageChannel.write(given, batch * sizeof(given[0]), handles, batch);

      // Moved into the process by the write.
      for (auto &duplicate : duplicates) {
        duplicate.release();
      }
      done += batch;
    }
  } catch (const std::exception &thrown) {
    desktop::base::logWarning("Could not give a process its image to protect: %s.", thrown.what());
  }
}

void buildProcess(const loader::Located &image, const loader::Source &libraries,
                  loader::ImageRegistry &images, const char *name,
                  desktop::base::Channel &serviceRegistry, desktop::base::Channel &provider,
                  desktop::base::System &system, const Grants &grants, StartOptions &options,
                  const std::vector<std::string> &arguments,
                  const std::vector<std::string> &environment, Launched &launched) {
  const auto &payload = image.payload;

  desktop::base::logDebug("Loading %s: %llu bytes at offset %llu, with libraries from %s.", name,
                          static_cast<unsigned long long>(payload.size),
                          static_cast<unsigned long long>(payload.offset), libraries.describe());

  // The far ends are placed in the new process's table at creation; this is the only time a handle
  // can be put into another process's table, and everything the program receives later arrives over
  // these.
  constexpr size_t kOwnHandles = 13;
  desktop::Handle handles[kOwnHandles + desktop::base::kMaxStartupHandles] = {
      serviceRegistry.handle()};
  size_t count = 1;

  // The image channel, whose far end the process only reads; see giveImage.
  auto imageChannel = desktop::base::Channel::create();
  imageChannel.second.replace(desktop::ChannelRights::kRead | desktop::ChannelRights::kTransfer);
  const size_t imageIndex = count;
  handles[count++] = imageChannel.second.handle();

  size_t providerIndex = 0;
  if (provider.valid()) {
    providerIndex = count;
    handles[count++] = provider.handle();
  }

  size_t systemIndex = 0;
  if (system.valid()) {
    systemIndex = count;
    handles[count++] = system.handle();
  }

  size_t standardInIndex = 0;
  if (options.standardIn.valid()) {
    standardInIndex = count;
    handles[count++] = options.standardIn.handle();
  }

  size_t standardOutIndex = 0;
  if (options.standardOut.valid()) {
    standardOutIndex = count;
    handles[count++] = options.standardOut.handle();
  }

  size_t standardErrorIndex = 0;
  if (options.standardError.valid()) {
    standardErrorIndex = count;
    handles[count++] = options.standardError.handle();
  }

  // A pipe or pseudoterminal end for each stream given no channel, its pages and then its event.
  const bool channels[3] = {options.standardIn.valid(), options.standardOut.valid(),
                            options.standardError.valid()};
  size_t ringIndex[3] = {};
  for (size_t stream = 0; stream < 3; ++stream) {
    auto &ring = options.rings[stream];
    if (!channels[stream] && ring.valid()) {
      ringIndex[stream] = count;
      handles[count++] = ring.pages.handle();
      handles[count++] = ring.event.handle();
    }
  }

  // The launcher's own, after every one the Loader gives, so the indices above do not depend on
  // them. launch has already refused more than the table has room for.
  const size_t startupIndex = count;
  for (const auto &startup : options.handles) {
    handles[count++] = startup.handle.handle();
  }

  auto created = phase("Creating the process", [&] {
    return desktop::base::Process::create(name, strlen(name), handles, count);
  });

  // Moved into the new process's table, so this process no longer holds them. The move is atomic,
  // so if the call throws, the caller still holds all of them.
  serviceRegistry.release();
  imageChannel.second.release();
  provider.release();
  system.release();
  options.standardIn.release();
  options.standardOut.release();
  options.standardError.release();
  for (size_t stream = 0; stream < 3; ++stream) {
    if (ringIndex[stream]) {
      options.rings[stream].pages.release();
      options.rings[stream].event.release();
    }
  }
  for (auto &startup : options.handles) {
    startup.handle.release();
  }

  launched.process = std::move(created.process);
  launched.space = std::move(created.space);
  launched.imageChannel = std::move(imageChannel.first);

  // Before any thread exists, so no exception the program raises escapes its supervisor, which is
  // this Loader. See LoaderService::supervise and kernel/exceptions.md.
  launched.supervisor = phase("Supervising the process", [&] {
    desktop::ChannelHandle channel;
    desktop::base::check(desktop::base::exceptionChannelCreate(
        launched.process.handle(), desktop::ExceptionStage::kSupervisor, 0, {}, &channel));
    return desktop::base::Channel(channel);
  });

  // Likewise, so a launcher that asked to debug the program attaches before its first instruction.
  if (options.suspended) {
    launched.suspension = desktop::base::SuspensionRef::of(launched.process.handle());
    launched.debugged = true;
  }

  // Before any thread exists, so the program never runs at another level. Raising a process takes a
  // System right no program is given, so the Loader uses its own.
  auto priority = options.priority ? std::min(grants.priority, *options.priority) : grants.priority;
  if (priority != desktop::ProcessPriority::kNormal) {
    phase("Setting the priority", [&] {
      desktop::base::check(desktop::base::processSetPriority(launched.process.handle(), priority,
                                                             desktop::base::systemHandle()));
    });
  }

  // Likewise, so the out-of-memory sweep never has a moment to choose it.
  if (grants.essential) {
    phase("Marking the process essential", [&] {
      desktop::base::check(desktop::base::processSetEssential(launched.process.handle(), true,
                                                              desktop::base::systemHandle()));
    });
  }

  // Before any thread exists too, so nothing the program does escapes it. The kernel ends a process
  // over its page limit at its next fault. See library/loader.md#restricted-launch.
  if (grants.memory) {
    phase("Limiting its memory", [&] {
      uint64_t previous = 0;
      desktop::base::check(
          desktop::base::processSetLimit(launched.process.handle(), desktop::ProcessLimit::kPages,
                                         (grants.memory + kPageSize - 1) / kPageSize, &previous));
    });
  }

  // Before any thread exists too. A process starts unable to make executable memory, and this
  // Loader, which can, passes that on only to a program that declared it compiles code. See
  // library/loader.md#executable-memory.
  if (grants.jit) {
    phase("Allowing executable memory", [&] {
      desktop::base::check(desktop::base::processSetAddressSpaceRights(
          launched.process.handle(), desktop::AddressSpaceRights::kAll));
    });
  }

  // The handle values of each channel in the new process, which mean nothing here. The program
  // reads them from its initial stack.
  loader::Bootstrap bootstrap;
  bootstrap.serviceRegistry = static_cast<uint64_t>(handles[0]);
  bootstrap.image = static_cast<uint64_t>(handles[imageIndex]);
  if (providerIndex) {
    bootstrap.provider = static_cast<uint64_t>(handles[providerIndex]);
  }
  if (systemIndex) {
    bootstrap.system = static_cast<uint64_t>(handles[systemIndex]);
  }
  if (standardInIndex) {
    bootstrap.standardIn = static_cast<uint64_t>(handles[standardInIndex]);
  }
  if (standardOutIndex) {
    bootstrap.standardOut = static_cast<uint64_t>(handles[standardOutIndex]);
  }
  if (standardErrorIndex) {
    bootstrap.standardError = static_cast<uint64_t>(handles[standardErrorIndex]);
  }
  for (size_t stream = 0; stream < 3; ++stream) {
    if (ringIndex[stream]) {
      bootstrap.rings[stream] = static_cast<uint64_t>(handles[ringIndex[stream]]);
      bootstrap.ringEvents[stream] = static_cast<uint64_t>(handles[ringIndex[stream] + 1]);
    }
  }
  for (size_t index = 0; index < options.handles.size(); ++index) {
    bootstrap.startup.push_back(
        {options.handles[index].id, static_cast<uint64_t>(handles[startupIndex + index])});
  }

  loader::Layout layout{};
  if (loader::isDynamic(payload)) {
    // Every object, placed and bound before the program runs. The module table tells the process
    // which objects it contains, since a relocated image does not record that.
    //
    // Kept after the process starts: objects opened later are bound against these, and their symbol
    // tables are only readable here.
    auto &objects = launched.objects;
    if (!loader::resolveGraph(libraries, image, name, objects)) {
      throw desktop::InvalidFormatException();
    }

    phase("Loading the object graph", [&] {
      loader::loadGraph(launched.space, launched.process.handle(), images, objects, launched.image,
                        launched.graph, layout.entryPoint, launched.debugged);
    });
    for (const auto &object : objects) {
      if (object.executable) {
        layout.phdrs = object.phdrs;
      }
    }

    // One reservation per object, so far.
    giveImage(launched, 0, launched.image.size());

    launched.image.push_back(phase("Placing the module table", [&] {
      return loader::placeModules(launched.space, launched.process.handle(), objects,
                                  bootstrap.modules);
    }));
  } else {
    launched.image.push_back(phase("Placing the image", [&] {
      return loader::placeImage(launched.space, launched.process.handle(), image, layout,
                                launched.debugged);
    }));
    giveImage(launched, 0, 1);
  }

  uintptr_t stackTop = 0;
  launched.stack = phase("Building the initial stack", [&] {
    return loader::buildStack(launched.space, launched.process.handle(), layout, name,
                              launched.path.c_str(), arguments, environment, bootstrap, stackTop);
  });

  // The last read of the files the process was made from.
  if (loader::fileLost()) {
    throw desktop::UnexpectedException();
  }

  desktop::base::logDebug(
      "%s is at %llx-%llx, entered at %llx with a stack at %llx, holding %llu, %llu and "
      "%llu.",
      name, static_cast<unsigned long long>(layout.base),
      static_cast<unsigned long long>(layout.limit),
      static_cast<unsigned long long>(layout.entryPoint), static_cast<unsigned long long>(stackTop),
      static_cast<unsigned long long>(bootstrap.serviceRegistry),
      static_cast<unsigned long long>(bootstrap.provider),
      static_cast<unsigned long long>(bootstrap.system));

  // The thread runs regardless of whether anything holds its handle, so the handle can be closed at
  // the end of this scope. The reservations cannot: they are the process's memory and last as long
  // as it does.
  phase("Starting the first thread", [&] {
    auto thread =
        desktop::base::Thread::create(launched.process, reinterpret_cast<void *>(layout.entryPoint),
                                      reinterpret_cast<void *>(stackTop), nullptr);
    thread.start();
  });
}

class LoaderService;

// One program's view of the service registry, on its bootstrap channel or on a channel it passed to
// connect.
//
// Each registry channel belongs to exactly one process (the loader kept the other end when creating
// it, and a connected one arrived over a channel that already belonged to it), so this is where
// calls become attributable. The work is done by LoaderService; this adds which session asked,
// which the message itself cannot say.
class SessionRegistry final : public desktop::rpc::ServiceRegistry::Service {
public:
  SessionRegistry(LoaderService &loader, uint64_t session, bool bootstrap)
      : loader_(loader), session_(session), bootstrap_(bootstrap) {}

  desktop::base::rpc::Handled open(OpenContext context) override;
  desktop::base::rpc::Handled connect(ConnectContext context) override;

private:
  LoaderService &loader_;
  const uint64_t session_;

  // The bootstrap channel only connects; see service_registry.capnp.
  const bool bootstrap_;
};

// One program's view of the Loader interface.
//
// Refers to its session by identifier rather than pointer, since this connection and the session
// both end with the process in no particular order. A call arriving after the session is collected
// finds nothing and fails.
class ConnectionLoader final : public desktop::rpc::Loader::Service {
public:
  // `mayEnd` is whether the session declared `loader:end`, which endPrograms requires.
  ConnectionLoader(LoaderService &loader, uint64_t session, bool mayEnd)
      : loader_(loader), session_(session), mayEnd_(mayEnd) {}

  desktop::base::rpc::Handled launch(LaunchContext context) override;
  desktop::base::rpc::Handled openObject(OpenObjectContext context) override;
  desktop::base::rpc::Handled closeObject(CloseObjectContext context) override;
  desktop::base::rpc::Handled endPrograms(EndProgramsContext context) override;
  desktop::base::rpc::Handled signal(SignalContext context) override;
  desktop::base::rpc::Handled setCrashHandler(SetCrashHandlerContext context) override;
  desktop::base::rpc::Handled widen(WidenContext context) override;
  desktop::base::rpc::Handled share(ShareContext context) override;
  desktop::base::rpc::Handled sees(SeesContext context) override;
  desktop::base::rpc::Handled actFor(ActForContext context) override;

private:
  LoaderService &loader_;
  const uint64_t session_;
  const bool mayEnd_;
};

// The loader's implementation, used both for itself and for callers.
//
// It serves two interfaces. ServiceRegistry is held by every process from creation and is how
// anything reaches anything: a name goes in, a channel comes out, and the program providing that
// name is started if needed. Loader is one of the services reached that way, and is how a program
// asks for another to be started directly, or for a shared object to be placed in its own address
// space.
//
// One object serves both because they share the same path: a program started by the kernel, at
// another's request, or because a declared name was opened is built the same way; only who is told
// afterward differs. The two classes above are per-caller fronts with no state of their own.
class LoaderService {
public:
  LoaderService(desktop::base::Executor &executor, const Archive &archive)
      : executor_(executor), archive_(archive) {}

  // The categories system.boot.traceCategories requests. Applied here rather than through the
  // environment, since the kernel starts the loader with none.
  void setTraceCategories(const std::string &requested) {
    traceRequest_ = requested;

    auto categories = desktop::base::traceParseCategories(traceRequest_.c_str());
    desktop::base::traceSetCategories(categories);

    // The kernel's mask is separate (it has no environment, and its records are ones no program can
    // produce), but it uses the same key so tracing a category means setting it in one place.
    desktop::base::traceControl(categories, nullptr);
  }

  // And what the command line asked to be logged, which is passed on and not applied: the loader's
  // own threshold was set before the first line it said, which is before there was a service here
  // to hold anything.
  void setLogSpecification(const std::string &requested) { logRequest_ = requested; }
  void setKeepLog(std::optional<std::string> path) { keepLog_ = std::move(path); }

  // What the manifests in the boot archive declare, read once before anything runs.
  //
  // A manifest that does not parse is reported and skipped rather than fatal. One bad file should
  // cost the service it describes and not the machine, and saying so at boot is what makes it
  // findable -- a service that silently did not exist would be discovered as a kNotFound much later
  // and much further away.
  void readManifests() {
    for (const auto &payload : archive_.reader.filesIn(kManifestDirectory)) {
      if (!isManifest(payload.name)) {
        continue;
      }

      loader::Declaration declaration;
      std::string error;
      if (!loader::parseManifest({static_cast<const char *>(payload.data), payload.size},
                                 declaration, error)) {
        desktop::base::logError("%.*s is not a manifest: %s.",
                                static_cast<int>(payload.path.size()), payload.path.data(),
                                error.c_str());
        continue;
      }

      auto program = declaration.program;
      auto services = declaration.services;
      if (!loader::addDeclaration(std::move(declaration), declarations_, error)) {
        desktop::base::logError("%.*s conflicts with another manifest: %s.",
                                static_cast<int>(payload.path.size()), payload.path.data(),
                                error.c_str());
        continue;
      }

      // Built as one string rather than logged in pieces, so the line reaches the Logger intact.
      std::string provided;
      for (const auto &service : services) {
        provided += ' ';
        provided += service;
      }

      desktop::base::logDebug("%.*s declares %s providing%s.",
                              static_cast<int>(payload.path.size()), payload.path.data(),
                              program.c_str(), provided.c_str());
    }
  }

  // Everything the loader does on its own initiative, in the required order.
  //
  // The system volume is mounted first, since it determines where everything else is read from.
  // Until then only the boot archive's images exist, and the archive holds only what mounting a
  // volume needs, so anything started earlier would have to be duplicated into the archive. After
  // mounting, programs come from the install.
  //
  // Wrapped in a try block, since an exception escaping a Task calls std::terminate, and this runs
  // a file system, a driver stack and an ELF loader.
  // Lets go of sealed files' images that no process holds, with their reference copies, each time
  // memory comes under pressure. Waits for the pressure to pass before watching again, since the
  // level stays set while it lasts and one release is all there is to give.
  desktop::base::Task trimUnderPressure() {
    desktop::PressureHandle pressure;
    if (desktop::base::systemPressureObject(&pressure) != SystemCallError::kSuccess) {
      desktop::base::logWarning("The memory pressure object could not be had, so unused images "
                                "are kept however short memory is.");
      co_return;
    }
    desktop::base::OwnedHandle held(pressure);

    for (;;) {
      co_await desktop::base::Awaitable(
          executor_, pressure, desktop::kSignalPressureWarning | desktop::kSignalPressureCritical);
      if (auto dropped = images_.trim()) {
        desktop::base::logInfo("Memory is short: let go of %zu unused images.", dropped);
      }
      co_await desktop::base::Awaitable(executor_, pressure, desktop::kSignalPressureNormal);
    }
  }

  // Asks the Logger to keep the log at keeplog='s path. Returns 0 once it does, the errno opening
  // the file failed with, or -1 when there is nothing to retry: the path is not absolute, or the
  // Logger could not be asked, each said here. A warning rather than a failure: the system runs
  // without a kept log.
  desktop::base::Async<int> keepLog() {
    if (keepLog_->empty() || ((*keepLog_)[0] != '/')) {
      desktop::base::logWarning("keeplog= needs an absolute path, not \"%s\"; the log is not kept.",
                                keepLog_->c_str());
      co_return -1;
    }

    auto status = SystemCallError::kSuccess;
    auto logger = co_await connectTo(kLoggerService, status);
    if (!logger.valid()) {
      desktop::base::logWarning("Could not reach the logger to keep the log: %ld.",
                                static_cast<long>(status));
      co_return -1;
    }

    desktop::base::rpc::Client transport(executor_, std::move(logger),
                                         desktop::rpc::Logger::kInterfaceId);
    desktop::rpc::Logger::Client client(transport);
    transport.start();

    auto request = client.keepRequest();
    request.setPath(*keepLog_);
    auto kept = co_await request.send();
    auto error = kept.ok() ? kept.results().getError() : -1;
    if (!kept.ok()) {
      desktop::base::logWarning("The logger could not keep the log: %ld.",
                                static_cast<long>(kept.status()));
    }

    transport.stop();
    co_return error;
  }

  // Returns once the boot no longer waits for a person to choose or unlock the user volume at the
  // lock screen: at once when one volume in the clear is it, when there is none, or without a
  // namespace to ask. See services/lock.md#unlocking-at-boot.
  desktop::base::Async<bool> untilUserVolume() {
    auto status = SystemCallError::kSuccess;
    auto service = co_await connectTo(kNamespaceService, status);
    if (!service.valid()) {
      co_return false;
    }
    desktop::base::rpc::Client transport(executor_, std::move(service),
                                         desktop::rpc::Vfs::kInterfaceId);
    desktop::rpc::Vfs::Client namespaces(transport);
    transport.start();

    uint32_t seen = 0;
    for (;;) {
      auto request = namespaces.userVolumesRequest();
      request.setSeen(seen);
      auto users = co_await request.send();
      if (!users.ok()) {
        desktop::base::logError("Could not ask whether the user volume is ready: %ld.",
                                static_cast<long>(users.status()));
        break;
      }
      if (!users.results().getWaiting()) {
        break;
      }
      if (seen == 0) {
        desktop::base::logInfo("The session starts once the user volume is chosen or unlocked.");
      }
      seen = users.results().getGeneration();
    }
    transport.stop();
    co_return true;
  }

  desktop::base::Task bootstrap(std::string initialProgram,
                                std::vector<std::string> initialEnvironment) {
    initialEnvironment_ = initialEnvironment;
    try {
      // Starts Vfs, which starts the file systems, the partition layer, the device manager and
      // their drivers, and completes the handover: connectTo adopts the installed catalog before
      // answering for this name.
      SystemCallError status = SystemCallError::kSuccess;
      auto namespaceChannel = co_await connectTo(kNamespaceService, status);
      if (!namespaceChannel.valid()) {
        if (status == SystemCallError::kBadFormat) {
          desktop::base::logError(
              "The system volume mounted but its /Desktop was rejected; nothing will start. The "
              "lines above show what differs.");
        } else {
          desktop::base::logError(
              "The system volume could not be mounted (%ld); nothing will start. The boot "
              "archive holds only what mounting it needs.",
              static_cast<long>(status));
        }

        co_return;
      }

      // Needed only for the activation it carried, so it is closed at the end of this scope. The
      // loader opens its own namespace connection whenever it starts a program from the volume.
      auto mounted = std::move(namespaceChannel);

      // As early as this, so a machine that stops before the session leaves a record wherever the
      // path is already reachable. A path on a locked user volume is not; see below.
      auto unkept = keepLog_ ? co_await keepLog() : 0;

      // Bind drivers the archive could not. The device manager's first pass only considered the
      // archive's drivers; the rest are on the volume just mounted, and this tells it so.
      //
      // A warning rather than a failure: a machine that binds nothing can still run, and the
      // initial program should get the chance to report what it found.
      auto devices = co_await connectTo(kDeviceService, status, 0, {"rescan"});
      if (devices.valid()) {
        desktop::base::rpc::Client transport(executor_, std::move(devices),
                                             desktop::rpc::DeviceRegistry::kInterfaceId);
        desktop::rpc::DeviceRegistry::Client registry(transport);
        transport.start();

        auto rescanned = co_await registry.rescanRequest().send();
        if (!rescanned.ok()) {
          desktop::base::logWarning("Device manager rescan failed: %ld.",
                                    static_cast<long>(rescanned.status()));
        }

        transport.stop();
      } else {
        desktop::base::logWarning("Could not reach the device manager to rescan: %ld.",
                                  static_cast<long>(status));
      }

      // Services with work of their own, started now rather than when first opened. Concurrently,
      // since none of them is something the initial program has to wait for.
      for (const auto &declaration : declarations_) {
        if (declaration.startAtBoot) {
          executor_.spawn(startService(declaration.services.front()));
        }
      }

      // The person's settings and files are on the user volume, so the session waits for it.
      co_await untilUserVolume();

      // Asked again, since the path may be on the user volume just unlocked. The Logger then copies
      // what the kernel's ring still holds of the boot so far.
      if (unkept > 0) {
        unkept = co_await keepLog();
      }
      if (unkept > 0) {
        desktop::base::logWarning("Could not keep the log in %s (%d); the log is not kept.",
                                  keepLog_->c_str(), unkept);
      }

      if (co_await startNamed(initialProgram, false, {}, {}, {}, std::move(initialEnvironment))) {
        // Info level, since this is the line that says the system came up.
        desktop::base::logInfo("%s is running.", initialProgram.c_str());
      } else {
        desktop::base::logError("%s could not be started off the system volume.",
                                initialProgram.c_str());
      }
    } catch (const std::exception &thrown) {
      desktop::base::logError("The loader could not bring the system up: %s.", thrown.what());
    }

    co_return;
  }

  // Starts a service by opening one of its names, and closes the connection once it answers. The
  // service runs on, as one does after its last caller leaves.
  desktop::base::Task startService(std::string name) {
    SystemCallError status = SystemCallError::kSuccess;
    auto opened = co_await connectTo(name, status);
    if (!opened.valid()) {
      desktop::base::logWarning("%s could not be started at boot: %ld.", name.c_str(),
                                static_cast<long>(status));
      co_return;
    }
  }

  // Starts a program and keeps its session.
  //
  // A service gets the channel its callers arrive on. Returns null rather than throwing, since
  // asking for a name the archive does not contain is normal, and after the handover it is the
  // usual case.
  //
  // This variant starts the archive's copy of a program, used to assemble the mount itself.
  Session *startBoot(const char *name, bool service, Grants grants = {}, StartOptions options = {},
                     std::vector<std::string> arguments = {},
                     std::vector<std::string> environment = {}) {
    ArchiveSource programs(archive_, service ? kServicesDirectory : kAppsDirectory);
    auto libraries = std::make_shared<ArchiveSource>(archive_, kLibrariesDirectory);

    loader::Located image;
    if (!programs.find(name, image)) {
      desktop::base::logWarning(
          "The boot archive has no %s in %.*s.", name,
          static_cast<int>((service ? kServicesDirectory : kAppsDirectory).size()),
          (service ? kServicesDirectory : kAppsDirectory).data());
      return nullptr;
    }

    // The declared spelling, whichever one the caller used. A program without a declaration has
    // its launcher's authority.
    const auto *catalogued = catalogDeclaration(name);
    Bounds bounds;
    auto declaration =
        options.approve(catalogued ? std::optional(*catalogued) : std::nullopt, bounds.declined);
    auto declared = loader::fullAccess();
    if (declaration) {
      name = catalogued->program.c_str();
      declared = loader::permissionsOf(*declaration);
    }

    if (!options.permissionsFor(name, declared, bounds)) {
      return nullptr;
    }
    // A program from the archive is the system's, and so an application of its own.
    options.openAs(declaration ? &*declaration : nullptr, name, {}, true, bounds);
    grants.jit = bounds.permissions.jit;
    grants.memory = bounds.permissions.memory;

    if (!service && options.needTerminal(declared)) {
      if (options.refuseTerminal()) {
        return nullptr;
      }
      return startBoot(kTerminalProgram.data(), false, {}, options.forTerminal(declared),
                       terminalArguments(name, arguments), std::move(environment));
    }

    auto path = std::string(service ? kServicesDirectory : kAppsDirectory) + '/' + name;
    return startWith(name, std::move(path), service, grants, std::move(bounds), image,
                     std::move(libraries), nullptr, std::move(options), std::move(arguments),
                     std::move(environment));
  }

  // The rest of starting a program, once its image and library source are known. Everything from
  // here is the same for archive and volume programs.
  Session *startWith(const char *name, std::string path, bool service, Grants grants, Bounds bounds,
                     const loader::Located &image, std::shared_ptr<const loader::Source> libraries,
                     std::unique_ptr<MappedImage> program, StartOptions options = {},
                     std::vector<std::string> arguments = {},
                     std::vector<std::string> environment = {}) {
    // Every process the loader builds inherits the request, so one setting reaches services as well
    // as programs started by users.
    if (!traceRequest_.empty()) {
      environment.push_back("DESKTOP_TRACE=" + traceRequest_);
    }

    if (!logRequest_.empty()) {
      environment.push_back("DESKTOP_LOG=" + logRequest_);
    }

    try {
      // Both ends are created before the process: one goes into it at creation, and the loader
      // keeps the other to answer it.
      auto registry = desktop::base::Channel::create();

      // Two invalid handles and no channel for a program that provides nothing.
      desktop::base::ChannelPair provided;
      if (service) {
        provided = desktop::base::Channel::create();
      }

      // The child may move this grant but cannot make a second live copy or attenuate one. The
      // Loader keeps the all-rights source and can prepare another grant independently.
      desktop::base::System system;
      if (grants.system != desktop::SystemRights::kNone) {
        system = desktop::base::SystemRef(desktop::base::systemHandle())
                     .duplicate(desktop::SystemRights::kTransfer | grants.system);
      }

      // Before adding anything, so each launch reclaims what earlier launches left behind. Nothing
      // else grows these lists, so sweeping here bounds them, and it runs whether or not this
      // launch succeeds.
      sweep();

      auto session = std::make_unique<Session>();
      session->id = ++lastSessionId_;
      session->name = name;
      // A program from the system, until startFromRoot says otherwise for one found elsewhere. It
      // is an application of its own only as the Loader starts it or opened, since a program that
      // starts it chooses its arguments and environment and may hold its process to debug: what
      // is kept for an application is never given to what another program can drive.
      session->application = name;
      session->kept = options.opened || options.again || !options.launcherSession;
      session->declared = std::move(bounds.declared);
      session->declined = std::move(bounds.declined);
      session->permissions = std::move(bounds.permissions);
      session->authority = std::move(bounds.authority);
      session->launcher = options.launcher;
      session->launcherSession = options.launcherSession;
      session->remote = options.remote;
      if (options.launcherSession) {
        session->launchers.push_back(options.launcherSession);
        if (const auto *starter = sessionById(options.launcherSession)) {
          for (auto above : starter->launchers) {
            if (session->launchers.size() >= kMaximumLaunchers) {
              break;
            }
            session->launchers.push_back(above);
          }
          if (!options.opened) {
            session->guest = starter->guest;
          }
        }
      }
      session->startedUnder = options.startedUnder ? options.startedUnder : options.ceiling;
      session->ownView = options.ownView;
      session->background = options.background;
      session->essential = grants.essential;

      // Before the graph is resolved, since the graph points into these mappings: the program's own
      // for the executable, and the source's for each library.
      session->launched.program = std::move(program);
      session->launched.libraries = libraries;
      session->launched.path = std::move(path);

      desktop::base::traceBegin(kTrace, "buildProcess");
      buildProcess(image, *libraries, images_, name, registry.second, provided.second, system,
                   grants, options, arguments, environment, session->launched);
      desktop::base::traceEnd(kTrace, "buildProcess");
      session->processId = session->launched.process.id();

      // The program can now make registry requests. Starting the server after the process is fine,
      // since the channel queues whatever arrives before it is read.
      session->registry = std::make_unique<SessionRegistry>(*this, session->id, true);
      session->server = std::make_unique<desktop::rpc::ServiceRegistry::Server>(
          executor_, std::move(registry.first), *session->registry);
      session->server->start();

      // The loader can now send connection requests, which may be queued before the program reads
      // anything, for the same reason.
      if (service) {
        session->transport = std::make_unique<desktop::base::rpc::Client>(
            executor_, std::move(provided.first), desktop::rpc::Provider::kInterfaceId);
        session->provided = std::make_unique<desktop::rpc::Provider::Client>(*session->transport);
        session->transport->start();
      }

      sessions_.push_back(std::move(session));

      // Releases the process's memory when it ends, and decides what happens to its unhandled
      // exceptions until then. Spawned last, since they refer to the session, which is only in the
      // list from here.
      auto started = sessions_.back().get();
      started->supervisor = std::move(started->launched.supervisor);
      started->supervising = true;
      executor_.spawn(reap(started));
      executor_.spawn(supervise(started));
      return started;
    } catch (const desktop::BusyException &) {
      // Its code would change under it. See library/loader.md#code-files.
      desktop::base::logWarning("%s was not started: it or a library it uses is open for writing.",
                                name);
      if (options.refusal) {
        *options.refusal = desktop::SystemCallError::kBusy;
      }
      (void)loader::restoreLostFiles();
      return nullptr;
    } catch (const std::exception &thrown) {
      // What a file that could not be read did to the launch depends on what was made of its
      // zeroes, so that is asked rather than taken from the exception.
      if (loader::restoreLostFiles()) {
        desktop::base::logError("%s was not started: it or a library it uses could not be read.",
                                name);
        if (options.refusal) {
          *options.refusal = desktop::SystemCallError::kUnexpected;
        }
        return nullptr;
      }
      desktop::base::logError("Starting %s failed: %s.", name, thrown.what());
      return nullptr;
    }
  }

  // Serves the registry for `session` on a channel the program passed to connect. Kept apart from
  // the session, since the program closes it as soon as its open is answered, and it ends with the
  // process in no particular order relative to the session.
  void connectRegistry(uint64_t session, desktop::base::Channel channel) {
    sweep();

    Registry registry;
    registry.service = std::make_unique<SessionRegistry>(*this, session, false);
    registry.server = std::make_unique<desktop::rpc::ServiceRegistry::Server>(
        executor_, std::move(channel), *registry.service);
    registry.server->start();
    registries_.push_back(std::move(registry));
  }

  desktop::base::rpc::Handled openService(uint64_t session,
                                          desktop::rpc::ServiceRegistry::OpenContext context) {
    std::string name = context.params().getName().cStr();

    // The loader provides this service itself, so it answers directly. Every program may open it,
    // and its one scope is checked by the method it allows.
    if (name == kLoaderService) {
      const auto *asking = sessionById(session);
      std::vector<std::string> scopes;
      if (!asking || !loader::allows(asking->permissions, name, scopes)) {
        context.fail(SystemCallError::kAccessDenied);
        co_return;
      }
      auto mayEnd = std::find(scopes.begin(), scopes.end(), kEndScope) != scopes.end();

      auto pair = desktop::base::Channel::create();

      Connection connection;
      connection.service = std::make_unique<ConnectionLoader>(*this, session, mayEnd);
      connection.server = std::make_unique<desktop::rpc::Loader::Server>(
          executor_, std::move(pair.first), *connection.service);
      connection.server->start();
      local_.push_back(std::move(connection));

      // Released because the reply moves it to the caller.
      context.handles.service = std::move(pair.second);
      context.reply();
      co_return;
    }

    auto status = SystemCallError::kSuccess;
    auto service = co_await connectTo(name, status, session, {}, context.params().getFacet().cStr(),
                                      context.params().getOptional());
    if (!service.valid()) {
      context.fail(status);
      co_return;
    }

    context.handles.service = std::move(service);
    context.reply();
    co_return;
  }

  // A channel to whichever service provides `name`, starting the declaring program if it is not
  // running. An invalid handle means failure, and `status` says why.
  //
  // Implements ServiceRegistry::open, and is also used by the loader to reach services itself (such
  // as the namespace), since it is the registry. `requester` is the requesting session, or zero for
  // the loader's own opens, which may open anything and pass `ownScopes` as their scopes. With
  // `optional`, a refusal is logged only at debug level (ServiceRegistry.open).
  desktop::base::Async<desktop::base::Channel>
  connectTo(const std::string &name, SystemCallError &status, uint64_t requester = 0,
            std::vector<std::string> ownScopes = {}, std::string facet = {},
            bool optional = false) {
    status = SystemCallError::kNotFound;

    auto declaration = declarationFor(name);
    if (!declaration) {
      desktop::base::logDebug("No manifest declares a service called %s.", name.c_str());
      co_return desktop::base::Channel();
    }

    // Only what the requester's manifest declares, checked before anything is started for it. See
    // library/loader.md#declared-use.
    auto scopes = std::move(ownScopes);
    if (requester) {
      const auto *asking = sessionById(requester);
      if (!asking) {
        status = SystemCallError::kAccessDenied;
        co_return desktop::base::Channel();
      }

      if (!loader::allows(asking->permissions, name, scopes)) {
        // Naming the gap: the person, on the review sheet, the manifest, or the launch, which
        // bounded the declaration. Restricted, so the baseline is not counted as declined.
        loader::Permissions declined;
        declined.uses = asking->declined;
        declined.restricted = true;
        std::vector<std::string> ignored;
        auto log = optional ? desktop::base::logDebug : desktop::base::logWarning;
        if (loader::allows(declined, name, ignored)) {
          log("%s asked for %s, which was not allowed on its review sheet.",
              asking->application.c_str(), name.c_str());
        } else if (!loader::allows(asking->declared, name, scopes)) {
          log("%s asked for %s, which its manifest does not declare.", asking->application.c_str(),
              name.c_str());
        } else if (const auto *launcher = sessionById(asking->launcherSession);
                   launcher && launcher->authority.full &&
                   !loader::allows(loader::fullAccess(), name, ignored)) {
          log("%s asked for %s, which only the system grants, so a command line does not pass it "
              "on: the launcher's Run row opens %s as itself.",
              asking->application.c_str(), name.c_str(), asking->name.c_str());
        } else {
          log("%s asked for %s, which its launch by %s did not grant.", asking->application.c_str(),
              name.c_str(), asking->launcher.c_str());
        }
        status = SystemCallError::kAccessDenied;
        co_return desktop::base::Channel();
      }

      if (asking->remote && loader::withheldRemotely(name)) {
        auto log = optional ? desktop::base::logDebug : desktop::base::logWarning;
        log("%s asked for %s, which a remote session does not have.", asking->application.c_str(),
            name.c_str());
        status = SystemCallError::kAccessDenied;
        co_return desktop::base::Channel();
      }

      // What of the namespace it sees, which the namespace serves it from what it is told here. See
      // services/files.md#file-views.
      if (name == kNamespaceService) {
        auto view = desktop::filesystem::view::scopesOf(asking->permissions.files);
        scopes.insert(scopes.end(), view.begin(), view.end());
      }
    }

    // A successful namespace activation replaces declarations_ while this call may be suspended on
    // the provider. Copy values rather than keep a pointer into the catalog another handler can
    // replace.
    auto program = declaration->program;
    Grants grants{declaration->system, declaration->priority};
    grants.essential = declaration->essential;

    // An open that reaches an instance as it ends is tried once more, against whatever that end
    // decides: another instance, or none for a service given up on or one that is restarting the
    // machine.
    auto &state = programState(program);
    for (auto attempt = 0;; ++attempt) {
      // Started on demand: that is the point of declaring services rather than registering them,
      // since nothing has to run first for the name to resolve.
      //
      // One start at a time for each program, so callers arriving together while it is not running
      // share the instance the first of them starts rather than each starting one. Only starts of
      // the same program wait for each other, since starting one can need another: every start
      // from the system volume opens the namespace.
      Session *instance = nullptr;
      {
        auto held = co_await state.starting.lock();
        if (state.withdrawn) {
          desktop::base::logDebug("%s is not started again until the machine restarts.",
                                  program.c_str());
          status = SystemCallError::kUnexpected;
          co_return desktop::base::Channel();
        }

        instance = running(program);

        // A service cannot open itself. The returned channel would lead to the caller's own
        // server, whose loop cannot run a reply while the caller is waiting here.
        if (instance && requester && (instance->id == requester)) {
          desktop::base::logDebug("%s asked for %s, which it provides itself.", program.c_str(),
                                  name.c_str());
          co_return desktop::base::Channel();
        }

        if (!instance) {
          desktop::base::logInfo("Starting %s to provide %s.", program.c_str(), name.c_str());

          instance = co_await startNamed(program, true, grants);
          if (!instance) {
            co_return desktop::base::Channel();
          }
        }
      }

      auto instanceId = instance->id;
      auto pair = desktop::base::Channel::create();

      // The service is handed the caller's end and replies once it has taken it. Awaiting the
      // reply means a successful open is one the service accepted, not just a message written to a
      // channel.
      //
      // The wait is safe even if the process has not started yet, since the channel queues
      // messages, and a process that dies without answering closes its end, which fails this call.
      auto request = instance->provided->connectRequest();
      request.handles.client = std::move(pair.second);
      request.setSession(requester);
      request.setService(name);
      request.setFacet(facet);
      if (const auto *asking = sessionById(requester)) {
        request.setApplication(asking->application);
        request.setSandbox(asking->permissions.files.temporary);
        request.setKept(asking->kept);
        request.setGuest(asking->guest);
        request.setRemote(asking->remote);
        auto launchers = request.initLaunchers(static_cast<unsigned>(asking->launchers.size()));
        for (unsigned at = 0; at < launchers.size(); ++at) {
          launchers.set(at, asking->launchers[at]);
        }

        // The handle lets the service charge the caller and nothing else; kDuplicate lets it pass
        // the charge on with work it hands another service.
        if (asking->launched.process.valid()) {
          request.handles.payer = asking->launched.process.duplicate(
              desktop::ProcessRights::kCharge | desktop::ProcessRights::kDuplicate |
              desktop::ProcessRights::kTransfer);
        }
      }

      auto scopeList = request.initScopes(static_cast<unsigned>(scopes.size()));
      for (unsigned at = 0; at < scopes.size(); ++at) {
        scopeList.set(at, scopes[at].c_str());
      }

      auto response = co_await request.send();
      if (!response.ok()) {
        if ((attempt == 0) && co_await endedMeanwhile(instanceId)) {
          desktop::base::logDebug("%s ended before it answered an open of %s.", program.c_str(),
                                  name.c_str());
          continue;
        }

        desktop::base::logWarning("%s refused a connection: %ld.", program.c_str(),
                                  static_cast<long>(response.status()));

        status = response.status();
        co_return desktop::base::Channel();
      }

      // The first accepted namespace connection is the boundary between bootstrap and the
      // installed system. The caller does not receive a usable namespace until the Loader has
      // validated and adopted the catalog mounted there; concurrent callers wait for that one
      // decision.
      if (name == kNamespaceService) {
        auto *accepted = sessionById(instanceId);
        if (!accepted || !co_await activateIfNeeded(*accepted)) {
          status = SystemCallError::kBadFormat;
          co_return desktop::base::Channel();
        }
      }

      status = SystemCallError::kSuccess;
      co_return std::move(pair.first);
    }
  }

  // Whether a session's process has ended, after waiting briefly for its reaper to record the end,
  // which decides whether the program may be started again. False for a process still running,
  // which refused an open of its own accord.
  desktop::base::Async<bool> endedMeanwhile(uint64_t id) {
    // Polled rather than waited on, as endPrograms does: the reaper already waits on the process,
    // and has nothing to do once the process has ended but record it.
    constexpr auto kSlice = std::chrono::milliseconds(25);
    constexpr int kSlices = 80;

    auto timer = desktop::base::TimerRef::create();
    for (auto waited = 0;; ++waited) {
      auto *session = sessionById(id);
      if (!session || session->ended) {
        co_return true;
      }

      // The provider channel closes as the ending process's handles are released, a moment before
      // the process reads as ended, so a closed one already means it is ending.
      uint32_t signals = 0;
      auto closed = session->transport->finished() ||
                    ((desktop::base::objectSignals(session->transport->channel(), &signals) ==
                      SystemCallError::kSuccess) &&
                     (signals & desktop::kSignalPeerClosed));
      if (!closed) {
        co_return false;
      }

      if (waited == kSlices) {
        co_return true;
      }

      timer.setAfter(kSlice);
      co_await desktop::base::Awaitable(executor_, timer.handle());
    }
  }

  // Starts a program from the namespace: the normal path once the system volume is mounted. The
  // archive supplies only what is needed before then.
  //
  // The first of `candidates` that exists is started; one that is missing moves on to the next, and
  // one that is there but cannot be started fails the launch rather than quietly running the next.
  // That is how a bare name prefers a bundle on the user volume to the system's program.
  desktop::base::Async<Session *> startFromNamespace(std::vector<std::string> candidates,
                                                     bool asService = false, Grants grants = {},
                                                     StartOptions options = {},
                                                     std::vector<std::string> arguments = {},
                                                     std::vector<std::string> environment = {}) {
    DESKTOP_TRACE_SCOPE(kTrace, "startFromNamespace");

    // Walked as the launcher sees the namespace, so a program it cannot see is missing, as are a
    // bundle's manifest and libraries. See services/files.md#file-views.
    desktop::base::traceBegin(kTrace, "reachNamespace");
    auto status = SystemCallError::kSuccess;
    auto service = co_await connectTo(
        kNamespaceService, status, 0,
        options.ceiling ? desktop::filesystem::view::scopesOf(options.ceiling->files)
                        : std::vector<std::string>{});
    if (!service.valid()) {
      desktop::base::logError("The loader could not reach the namespace: %ld.",
                              static_cast<long>(status));
      co_return nullptr;
    }

    desktop::base::rpc::Client namespaceTransport(executor_, std::move(service),
                                                  desktop::rpc::Vfs::kInterfaceId);
    desktop::rpc::Vfs::Client namespaces(namespaceTransport);
    namespaceTransport.start();

    auto rooted = co_await namespaces.rootRequest().send();
    desktop::base::traceEnd(kTrace, "reachNamespace");
    if (!rooted.ok()) {
      desktop::base::logError("The namespace did not return a root: %ld.",
                              static_cast<long>(rooted.status()));
      co_return nullptr;
    }

    desktop::base::rpc::Client rootTransport(executor_, rooted.handles.root.take(),
                                             desktop::rpc::Directory::kInterfaceId);
    desktop::rpc::Directory::Client root(rootTransport);
    rootTransport.start();

    auto *session =
        co_await startFromRoot(root, std::move(candidates), asService, grants, std::move(options),
                               std::move(arguments), std::move(environment));

    rootTransport.stop();
    namespaceTransport.stop();
    co_return session;
  }

  // startFromNamespace's work once the namespace root is reached.
  //
  // `interpreted` is set when the program is a file's interpreter, which is not then read for an
  // interpreter line of its own.
  desktop::base::Async<Session *> startFromRoot(desktop::rpc::Directory::Client &root,
                                                std::vector<std::string> candidates, bool asService,
                                                Grants grants, StartOptions options,
                                                std::vector<std::string> arguments,
                                                std::vector<std::string> environment,
                                                bool interpreted = false) {
    std::string path;
    desktop::vfs::Opened opened;
    desktop::base::traceBegin(kTrace, "walkToProgram");
    for (auto &candidate : candidates) {
      candidate = posixProgramPath(candidate, kToolsDirectory);
      opened = co_await desktop::vfs::openPath(executor_, root, candidate);
      if (opened.status != SystemCallError::kNotFound) {
        path = std::move(candidate);
        break;
      }
      desktop::base::logDebug("%s is not there.", candidate.c_str());
    }
    desktop::base::traceEnd(kTrace, "walkToProgram");

    if (path.empty()) {
      co_return nullptr;
    }
    // The text of the link the path ends in, if it is one. See the declaration below.
    auto linked = opened.followed;
    // A directory, or a path naming none at all such as "/", is not a program: a caller's mistake,
    // such as a person running a folder from the launcher, refused as a missing program is.
    if ((opened.ok() && !opened.file.valid()) || (opened.status == SystemCallError::kInvalid)) {
      desktop::base::logDebug("%s is not a program.", path.c_str());
      co_return nullptr;
    }
    if (!opened.ok()) {
      desktop::base::logWarning("%s could not be opened as a program: %ld.", path.c_str(),
                                static_cast<long>(opened.status));
      co_return nullptr;
    }

    auto lastSlash = path.rfind('/');
    if (!lastSlash || (lastSlash == std::string::npos)) {
      desktop::base::logWarning("%s does not name a program inside a directory.", path.c_str());
      co_return nullptr;
    }

    auto name = path.substr(lastSlash + 1);
    auto directory = path.substr(0, lastSlash);

    auto program = std::make_unique<MappedImage>();
    program->name = name;
    desktop::base::traceBegin(kTrace, "mapProgram");
    auto mapped = co_await mapImage(executor_, std::move(opened.file), *program);
    desktop::base::traceEnd(kTrace, "mapProgram");

    // A program its owner may not read and run is not started, whoever asks, as POSIX's exec
    // refuses one. See services/files.md#permissions.
    auto runnable = mapped && (program->mode & desktop::filesystem::kOwnerExecute);
    if (!runnable && (mapped || program->unreadable)) {
      desktop::base::logWarning("%s was not started: its mode does not let it be read and run.",
                                path.c_str());
      if (options.refusal) {
        *options.refusal = SystemCallError::kAccessDenied;
      }
    }
    if (!runnable) {
      co_return nullptr;
    }

    // A file starting with #! is run by the interpreter its first line names, given the line's
    // argument, if any, and then the file's path in place of the program's own name. See
    // library/loader.md#interpreter-lines.
    auto line = readInterpreterLine(
        std::string_view(static_cast<const char *>(program->payload.data), program->payload.size));
    if (loader::restoreLostFiles()) {
      desktop::base::logWarning("%s was not started: it could not be read.", path.c_str());
      if (options.refusal) {
        *options.refusal = SystemCallError::kUnexpected;
      }
      co_return nullptr;
    }
    if (line.present) {
      if (!line.valid || interpreted || asService) {
        desktop::base::logWarning("%s was not started: %s.", path.c_str(),
                                  !line.valid ? "its #! line names no absolute path to run it with"
                                  : asService ? "a service must be an image"
                                              : "it names a script to run it with");
        co_return nullptr;
      }

      std::vector<std::string> interpreterArguments{line.interpreter};
      if (!line.argument.empty()) {
        interpreterArguments.push_back(std::move(line.argument));
      }
      interpreterArguments.push_back(path);
      for (size_t index = 1; index < arguments.size(); ++index) {
        interpreterArguments.push_back(std::move(arguments[index]));
      }
      program.reset();
      co_return co_await startFromRoot(root, {std::move(line.interpreter)}, false, grants,
                                       std::move(options), std::move(interpreterArguments),
                                       std::move(environment), true);
    }

    // A system program uses the system's libraries and nothing else. Any other program is in a
    // bundle, with its private libraries in a Libraries directory beside the bundle's program,
    // ahead of the system's. A program further inside a bundle, such as a helper in a
    // subdirectory, is the bundle's too; one in no bundle has its own directory as one.
    auto libraries = co_await librariesAt(root, std::string(kLibrariesDirectory));
    if (!libraries) {
      co_return nullptr;
    }

    auto bundle = directory;
    auto tool = desktop::filesystem::sameName(directory, kToolsDirectory);
    auto service = desktop::filesystem::sameName(directory, kServicesDirectory);
    auto installed = desktop::filesystem::sameName(directory, kAppsDirectory) || tool || service;

    // A service's program runs only as the service, which the Loader starts: started as a program
    // it would have the service's declaration with a launcher holding its process. See
    // library/loader.md#bounded-launches.
    if (service && !asService) {
      desktop::base::logWarning("%s was not started: it is a service's program, which only the "
                                "Loader starts, as the service.",
                                path.c_str());
      if (options.refusal) {
        *options.refusal = SystemCallError::kAccessDenied;
      }
      co_return nullptr;
    }
    auto bundled = !installed &&
                   desktop::filesystem::sameName(directory.substr(directory.rfind('/') + 1), name);
    if (!installed && !bundled && !path.starts_with(kSystemRoot)) {
      bundled = co_await bundleContaining(root, directory, bundle);
    }

    if (!path.starts_with(kSystemRoot)) {
      auto where = bundle + '/' + std::string(kLibrariesName);
      std::shared_ptr<const loader::Source> bundle;
      if (!co_await bundleLibrariesAt(root, where, bundle)) {
        co_return nullptr;
      }
      libraries =
          std::make_shared<BundleSource>(std::move(bundle), std::move(libraries),
                                         where + " and " + std::string(kLibrariesDirectory));
    }

    // What it declares. A program installed in the system's Apps or Services directory has its
    // catalog declaration. A bundle, a directory named after its program, may carry its own
    // manifest, which every program in the bundle uses. Anything else has no ceiling of its own and
    // runs with its launcher's authority, so a program elsewhere cannot borrow an installed one's
    // declaration by taking its name. Names are matched ignoring case, as the file system matched
    // them to reach the program, and an installed program takes its declared spelling.
    //
    // A link there declares nothing by its own name: the program it names beside it does, and a
    // link to anything else has no declaration. So a toybox command, a link to toybox, runs with
    // its launcher's authority even when it is named like a service, as `logger` and `time` are.
    auto declaredAs = linked.empty() ? name : linked;
    if (!linked.empty() && (linked.find('/') != std::string::npos)) {
      declaredAs.clear();
    }
    auto declared = loader::fullAccess();
    std::optional<loader::Declaration> declaration;
    if (installed && !declaredAs.empty()) {
      if (const auto *found = catalogDeclaration(declaredAs)) {
        name = found->program;
        declaration = *found;
      }
    } else if (bundled) {
      if (!co_await bundleDeclarationAt(root, bundle, bundle.substr(bundle.rfind('/') + 1),
                                        declaration)) {
        co_return nullptr;
      }
    }

    // Whether it is an application of its own, which services keep state for and which is opened
    // with a view of its own: a program of the system's but a tool, which runs as a command line
    // runs it however it is started, or one in an installed bundle.
    auto kept = (installed && !tool) ||
                (bundled && co_await installedApplication(root, bundle, declaration.has_value()));
    Bounds bounds;
    declaration = options.approve(std::move(declaration), bounds.declined);
    if (declaration) {
      declared = loader::permissionsOf(*declaration);
    }

    if (!options.permissionsFor(path, declared, bounds)) {
      co_return nullptr;
    }
    options.openAs(declaration ? &*declaration : nullptr, name, bundled ? bundle : std::string(),
                   kept, bounds);
    grants.jit = bounds.permissions.jit;
    grants.memory = bounds.permissions.memory;

    // Started again inside a Terminal, which launches it by the path just found.
    if (!asService && options.needTerminal(declared)) {
      if (options.refuseTerminal()) {
        co_return nullptr;
      }
      co_return co_await startNamed(std::string(kTerminalProgram), false, {},
                                    options.forTerminal(declared),
                                    terminalArguments(path, arguments), std::move(environment));
    }

    // An opened program's data directory is made before it starts, since its view holds the
    // directory but not the one it is made in.
    if (options.opened && !bounds.permissions.files.full) {
      co_await makeDataDirectory(root, loader::dataDirectory(name));
    }

    loader::Located image{program->payload, program->pages, sealedPath(path)};
    auto startedBy = options.again ? options.launcher : std::string();
    desktop::base::traceBegin(kTrace, "startWith");
    auto *session = startWith(name.c_str(), path, asService, grants, std::move(bounds), image,
                              std::move(libraries), std::move(program), std::move(options),
                              std::move(arguments), std::move(environment));
    desktop::base::traceEnd(kTrace, "startWith");
    if (session && !installed) {
      session->application = path;
    }
    if (session) {
      session->kept =
          session->kept && kept && (startedBy.empty() || (startedBy == session->application));
    }

    co_return session;
  }

  // Whether the bundle at `bundle` is installed, and so an application of its own: directly in
  // /User/Apps (loader::installedBundle), with a Manifest.json, which `manifested` says it has, and
  // named like no program of the system's, so that no bundle takes a system program's name, data
  // directory, sandbox or settings. See library/loader.md#installed-bundles.
  desktop::base::Async<bool> installedApplication(desktop::rpc::Directory::Client &root,
                                                  const std::string &bundle, bool manifested) {
    if (!loader::installedBundle(bundle)) {
      co_return false;
    }
    if (!manifested) {
      desktop::base::logDebug("%s has no %.*s, so it is not installed.", bundle.c_str(),
                              static_cast<int>(kBundleManifestName.size()),
                              kBundleManifestName.data());
      co_return false;
    }
    auto name = bundle.substr(bundle.rfind('/') + 1);
    for (auto directory : {kAppsDirectory, kToolsDirectory, kServicesDirectory}) {
      auto system = std::string(directory) + '/' + name;
      auto opened = co_await desktop::vfs::openPath(executor_, root, system);
      if (opened.status != SystemCallError::kNotFound) {
        desktop::base::logWarning("%s is named like the system's %s, so it is not installed.",
                                  bundle.c_str(), system.c_str());
        co_return false;
      }
    }
    co_return true;
  }

  // Makes the directory at `path`, and the one holding it, where they are missing. A failure is
  // logged and left for the program to meet as a directory it cannot reach, since a missing user
  // volume is no reason not to start it.
  desktop::base::Async<bool> makeDataDirectory(desktop::rpc::Directory::Client &root,
                                               std::string path) {
    for (auto step : {path.substr(0, path.rfind('/')), path}) {
      auto parent = co_await desktop::vfs::openParent(executor_, root, step);
      if (!parent.ok() || !parent.directory.valid()) {
        desktop::base::logWarning("%s could not be made: %ld.", path.c_str(),
                                  static_cast<long>(parent.status));
        co_return false;
      }

      desktop::base::rpc::Client transport(executor_, std::move(parent.directory),
                                           desktop::rpc::Directory::kInterfaceId);
      desktop::rpc::Directory::Client directory(transport);
      transport.start();
      auto request = directory.createRequest();
      request.setName(parent.name.c_str());
      request.setDirectory(true);
      request.setMode(desktop::filesystem::kDirectoryMode);
      auto made = co_await request.send();
      transport.stop();
      if (!made.ok() && (made.status() != SystemCallError::kExists)) {
        desktop::base::logWarning("%s could not be made: %ld.", step.c_str(),
                                  static_cast<long>(made.status()));
        co_return false;
      }
    }
    co_return true;
  }

  // `launcher` is the session the request came from, whose permissions bound the program if it is
  // restricted.
  desktop::base::rpc::Handled launch(uint64_t launcher,
                                     desktop::rpc::Loader::LaunchContext context) {
    std::string requested = context.params().getName().cStr();
    desktop::base::logDebug("A program asked for %s to be started.", requested.c_str());

    std::vector<std::string> arguments;
    for (auto argument : context.params().getArguments()) {
      arguments.emplace_back(argument.cStr());
    }

    std::vector<std::string> environment;
    for (auto entry : context.params().getEnvironment()) {
      environment.emplace_back(entry.cStr());
    }

    // The streams the caller chose, if any. Claimed here so every exit path closes them, since they
    // are already in this process's table and a failed launch must not leak them.
    StartOptions options;
    options.suspended = context.params().getDebug();
    auto crashHandler = context.paramHandles.crashHandler.take();
    options.standardIn = context.paramHandles.standardIn.take();
    options.standardOut = context.paramHandles.standardOut.take();
    options.standardError = context.paramHandles.standardError.take();
    options.rings[0] = {context.paramHandles.standardInRing.take(),
                        context.paramHandles.standardInRingEvent.take()};
    options.rings[1] = {context.paramHandles.standardOutRing.take(),
                        context.paramHandles.standardOutRingEvent.take()};
    options.rings[2] = {context.paramHandles.standardErrorRing.take(),
                        context.paramHandles.standardErrorRingEvent.take()};
    options.terminal = context.params().getTerminal();
    switch (context.params().getPriority()) {
    case ::LaunchPriority::NORMAL:
      break;
    case ::LaunchPriority::LOW:
      options.priority = desktop::ProcessPriority::kLow;
      break;
    case ::LaunchPriority::IDLE:
      options.priority = desktop::ProcessPriority::kIdle;
      break;
    default:
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    // The launcher's own handles, checked before anything is started so a refused launch starts
    // nothing. Every one present, since a child could not tell a missing handle from one it was not
    // meant to have, and each identifier once, since only one handle could be taken by it.
    auto &given = context.paramHandles.handles;
    auto ids = context.params().getHandleIds();
    if ((given.size() != ids.size()) || (given.size() > desktop::base::kMaxStartupHandles)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    for (unsigned index = 0; index < ids.size(); ++index) {
      for (unsigned earlier = 0; earlier < index; ++earlier) {
        if (ids[earlier] == ids[index]) {
          context.fail(desktop::SystemCallError::kInvalid);
          co_return;
        }
      }
      if (!given[index].valid()) {
        context.fail(desktop::SystemCallError::kInvalid);
        co_return;
      }
      options.handles.push_back({ids[index], given[index].take()});
    }

    // A restricted launch is exactly what it asks for, and the launcher's authority bounds it
    // whether it asks or not. See library/loader.md#bounded-launches.
    if (context.params().hasRestriction()) {
      auto restriction = context.params().getRestriction();
      loader::Permissions asked;
      asked.restricted = true;
      asked.jit = restriction.getJit();
      for (auto entry : restriction.getUses()) {
        asked.uses.emplace_back(entry.cStr());
      }
      for (auto entry : restriction.getOptional()) {
        asked.optional.emplace_back(entry.cStr());
      }
      if (restriction.getView()) {
        asked.files.full = false;
        for (auto grant : restriction.getFiles()) {
          asked.files.grants.push_back({grant.getPath().cStr(), grant.getWrite()});
        }
      }
      asked.files.temporary = restriction.getTemporary().cStr();
      asked.memory = restriction.getMemory();
      asked.bounds = restriction.getBounds();

      std::string error;
      if (!asked.files.temporary.empty() &&
          !desktop::filesystem::view::checkTemporary(asked.files.temporary)) {
        error = "\"" + asked.files.temporary + "\" cannot name a private /tmp";
      }
      if (!error.empty() || !loader::checkRestriction(asked, error) ||
          !desktop::filesystem::view::checkGrants(asked.files.grants, error)) {
        desktop::base::logWarning("A restricted launch of %s was refused: %s.", requested.c_str(),
                                  error.c_str());
        context.fail(desktop::SystemCallError::kInvalid);
        co_return;
      }
      options.restriction = std::move(asked);
    }

    const auto *starter = sessionById(launcher);
    if (!starter) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    // Every launch a program asks for is bounded by its authority, full access included, which
    // covers only the person's uses (loader::kFullAccess). Only the Loader's own starts and opened
    // programs have no ceiling. See library/loader.md#bounded-launches.
    options.ceiling = starter->authority;
    options.launcher = starter->application;
    options.launcherSession = starter->id;

    // A profile launch is bounded by where the launcher was started instead, for a launcher given
    // loader:profile: the person's authority for a Terminal the desktop opened, which no ceiling
    // bounded, so that what a setting or a command line names never starts with the system's. One
    // without the scope, such as a Terminal started by a program that lacks it and so could not
    // pass it on, is bounded by its own authority as any launch is. See
    // library/loader.md#profile-launches.
    if (context.params().getProfile() && hasScope(*starter, loader::kProfileScope)) {
      options.ceiling = starter->startedUnder.value_or(loader::fullAccess());
      options.ownView = true;
      options.again = starter->kept && !starter->startedUnder && !options.restriction &&
                      !context.params().getDebug();
    }
    if (options.restriction && !options.restriction->files.full) {
      options.ownView = true;
    }

    // An opened program is bounded by its declaration alone, as the Loader's own starts are, and
    // sees what an opened program sees, with the files the program asking for it chose to give
    // added. See library/loader.md#opened-programs.
    for (auto grant : context.params().getGrants()) {
      options.grants.push_back({grant.getPath().cStr(), grant.getWrite()});
    }
    if (context.params().getOpen()) {
      if (!hasScope(*starter, loader::kOpenScope)) {
        desktop::base::logWarning("%s asked to open %s without loader:open.",
                                  starter->application.c_str(), requested.c_str());
        context.fail(desktop::SystemCallError::kAccessDenied);
        co_return;
      }

      std::string error;
      if (options.restriction || context.params().getProfile() ||
          !desktop::filesystem::view::checkGrants(options.grants, error)) {
        context.fail(desktop::SystemCallError::kInvalid);
        co_return;
      }

      if (!options.grants.empty()) {
        const auto *grantor =
            grantorFor(context.params().getGrantor(), context.params().getAsker());
        if (!grantor || !desktop::filesystem::view::within({false, options.grants, {}},
                                                           grantor->permissions.files)) {
          desktop::base::logWarning("%s was not opened with files %s does not see.",
                                    requested.c_str(),
                                    grantor ? grantor->application.c_str() : "a program");
          context.fail(desktop::SystemCallError::kAccessDenied);
          co_return;
        }
      }
      // Folders a person chose for the application, which no program passes on.
      std::vector<desktop::filesystem::FileGrant> kept;
      for (auto grant : context.params().getKept()) {
        kept.push_back({grant.getPath().cStr(), grant.getWrite()});
      }
      if (!desktop::filesystem::view::checkGrants(kept, error)) {
        context.fail(desktop::SystemCallError::kInvalid);
        co_return;
      }
      options.grants.insert(options.grants.end(), kept.begin(), kept.end());

      // Files beside the intent's that the program reads with them, to read, where the program
      // that asked sees them whole. See services/open.md#related-files.
      std::vector<desktop::filesystem::FileGrant> related;
      for (auto grant : context.params().getRelated()) {
        related.push_back({grant.getPath().cStr(), false});
      }
      if (!desktop::filesystem::view::checkGrants(related, error)) {
        context.fail(desktop::SystemCallError::kInvalid);
        co_return;
      }
      if (const auto *grantor = related.empty() ? nullptr
                                                : grantorFor(context.params().getGrantor(),
                                                             context.params().getAsker())) {
        for (auto &grant : related) {
          if (desktop::filesystem::view::covered(grantor->permissions.files, grant.path) &&
              std::ranges::none_of(options.grants, [&](const auto &held) {
                return desktop::filesystem::view::same(held.path, grant.path);
              })) {
            options.grants.push_back(std::move(grant));
          }
        }
      }

      options.opened = true;
      options.ownView = true;
      options.ceiling.reset();
      environment = openedEnvironment(environment);

      if (auto approval = context.params().getApproval(); approval.getGiven()) {
        loader::Approval approved;
        for (auto use : approval.getUses()) {
          approved.uses.emplace_back(use.cStr());
        }
        for (auto folder : approval.getFiles()) {
          approved.files.push_back({folder.getPath().cStr(), folder.getWrite()});
        }
        options.approval = std::move(approved);
      }
    } else if (!options.grants.empty() || context.params().getApproval().getGiven() ||
               context.params().hasKept() || context.params().hasRelated()) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    } else if (auto granting = context.params().getGrantor()) {
      // A restricted view the Open service asks for on a program's behalf, as its helper reads the
      // files that program named, must be within what that program sees. See
      // services/open.md#the-sniffer.
      if (!hasScope(*starter, loader::kOpenScope)) {
        desktop::base::logWarning("%s named a grantor for %s without loader:open.",
                                  starter->application.c_str(), requested.c_str());
        context.fail(desktop::SystemCallError::kAccessDenied);
        co_return;
      }
      if (!options.restriction || options.restriction->files.full) {
        context.fail(desktop::SystemCallError::kInvalid);
        co_return;
      }
      const auto *grantor = grantorFor(granting, context.params().getAsker());
      if (!grantor || !desktop::filesystem::view::within(options.restriction->files,
                                                         grantor->permissions.files)) {
        desktop::base::logWarning("%s was not started to read files %s does not see.",
                                  requested.c_str(),
                                  grantor ? grantor->application.c_str() : "a program");
        context.fail(desktop::SystemCallError::kAccessDenied);
        co_return;
      }
    }

    // A Terminal would run under the same bounds as the program in it, which a Terminal needing
    // windows could rarely start under, so a restricted launch, or one by a restricted program,
    // cannot ask for one.
    if (options.terminal && (options.restriction || starter->authority.restricted)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    options.background = context.params().getBackground();
    if (options.background && options.terminal) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    if (options.background && endingApps_) {
      context.fail(desktop::SystemCallError::kNotReady);
      co_return;
    }

    std::string linux = context.params().getLinux().cStr();
    if (!linux.empty() && !hasScope(*starter, loader::kLinuxScope)) {
      desktop::base::logWarning("%s asked to start %s for Linux without loader:linux.",
                                starter->application.c_str(), requested.c_str());
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    if (!linux.empty() && !namesGuest(linux)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    options.remote = context.params().getRemote();
    if (options.remote && !hasScope(*starter, loader::kRemoteScope) &&
        !hasScope(*starter, loader::kOpenScope)) {
      desktop::base::logWarning("%s asked to start %s in a remote session without loader:remote.",
                                starter->application.c_str(), requested.c_str());
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    // What a program in a remote session starts stays in it, whichever it asks for.
    if (starter->remote) {
      options.remote = starter->remote;
    }

    auto refusal = desktop::SystemCallError::kNotFound;
    options.refusal = &refusal;

    // Once the installed catalog is active, bare names resolve through it as well. An absolute path
    // can still launch an image outside the catalog's Apps directory.
    auto *session = requested.starts_with('/')
                        ? co_await startFromNamespace({requested}, false, {}, std::move(options),
                                                      std::move(arguments), std::move(environment))
                        : co_await startNamed(requested, false, {}, std::move(options),
                                              std::move(arguments), std::move(environment));
    if (!session) {
      // At this level, a missing archive entry and an image that failed to load look the same: the
      // name does not refer to something startable. A restriction asking for more says so.
      context.fail(refusal);
      co_return;
    }

    // Set before anything can read the process's exceptions: supervise runs on this executor, and
    // nothing has yielded to it since the process started.
    session->crashHandler = std::move(crashHandler);

    // As is who it is to its services: none has been asked for yet. See library/loader.md#linux.
    if (!linux.empty()) {
      session->application = linux;
      session->kept = true;
    }

    // A duplicate, since sending a handle moves it and the loader must keep its own. The caller
    // gets what waiting for the process, reading its exit code, asking it to stop, suspending it as
    // a shell stops a job and ending it need, and for a program it asked to debug, everything:
    // inspecting and controlling it, with the suspension that keeps it from starting until the
    // caller is ready. See kernel/exceptions.md and kernel/attention.md.
    try {
      auto rights = options.suspended
                        ? desktop::ProcessRights::kAll
                        : (desktop::ProcessRights::kObserve | desktop::ProcessRights::kTerminate |
                           desktop::ProcessRights::kAttention | desktop::ProcessRights::kSuspend |
                           desktop::ProcessRights::kDuplicate | desktop::ProcessRights::kTransfer);
      context.handles.process = session->launched.process.duplicate(rights);
      if (options.suspended) {
        context.handles.suspension = std::move(session->launched.suspension);
      }
    } catch (const std::exception &thrown) {
      context.fail(desktop::base::errorOf(thrown));
      co_return;
    }

    context.results().setSession(session->id);
    context.reply();
    co_return;
  }

  // An opened program's environment: the initial program's, with the kind of terminal it is given
  // from what the Open service asked for, whose value could name nothing but one.
  std::vector<std::string> openedEnvironment(const std::vector<std::string> &asked) const {
    auto environment = initialEnvironment_;
    for (const auto &entry : asked) {
      for (std::string_view name : {"TERM=", "COLORTERM="}) {
        auto value = std::string_view(entry).substr(std::min(name.size(), entry.size()));
        if (!entry.starts_with(name) || value.empty() || (value.size() > 64) ||
            !std::ranges::all_of(value, [](unsigned char character) {
              return std::isalnum(character) || std::strchr("-_.+", character);
            })) {
          continue;
        }
        std::erase_if(environment, [&](const std::string &held) { return held.starts_with(name); });
        environment.push_back(entry);
      }
    }
    return environment;
  }

  // Whether `linux` may name a Linux guest. VmManager knows which installed bundles are Linux
  // tools.
  static bool namesGuest(const std::string &linux) {
    return desktop::applications::isLinux(linux) || loader::installedProgram(linux);
  }

  // Whether `session` was given `loader:<scope>`.
  static bool hasScope(const Session &session, std::string_view scope) {
    std::vector<std::string> scopes;
    return loader::allows(session.permissions, kLoaderService, scopes) &&
           (std::find(scopes.begin(), scopes.end(), scope) != scopes.end());
  }

  // The session `grantor` names, if it may grant files for `asker`: the same session or one it
  // launched, as a Terminal passes on what its shell sees. Any session when `asker` is zero, which
  // only a caller given loader:open names. Null otherwise.
  const Session *grantorFor(uint64_t grantor, uint64_t asker) {
    const auto *found = sessionById(grantor);
    if (!found || (asker && (grantor != asker) && (found->launcherSession != asker))) {
      return nullptr;
    }
    return found;
  }

  // Adds files to a running program's view, for a caller given loader:open, as the files of
  // `grantor`, when the caller names one, as it sees them. See library/loader.md#opened-programs.
  desktop::base::rpc::Handled widen(uint64_t caller, desktop::rpc::Loader::WidenContext context) {
    const auto *asking = sessionById(caller);
    if (!asking || !hasScope(*asking, loader::kOpenScope)) {
      desktop::base::logWarning("%s asked to widen a file view without loader:open.",
                                asking ? asking->application.c_str() : "A collected session");
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    std::vector<desktop::filesystem::FileGrant> grants;
    auto chosen = context.params().getChosen();
    for (auto grant : context.params().getGrants()) {
      grants.push_back({grant.getPath().cStr(), grant.getWrite(), false, chosen});
    }
    std::string error;
    if (!desktop::filesystem::view::checkGrants(grants, error)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    auto id = context.params().getSession();
    auto *target = sessionById(id);
    if (!target || target->ended) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (auto granting = context.params().getGrantor()) {
      const auto *grantor = grantorFor(granting, context.params().getAsker());
      // Optional grants the grantor does not see whole are left out.
      if (grantor && context.params().getOptional()) {
        std::erase_if(grants, [&](const desktop::filesystem::FileGrant &grant) {
          return !desktop::filesystem::view::covered(grantor->permissions.files, grant.path);
        });
      }
      if (!grantor || grantor->ended ||
          !desktop::filesystem::view::seenBy(grantor->permissions.files, grants)) {
        desktop::base::logWarning("%s was not given files %s does not see.",
                                  target->application.c_str(),
                                  grantor ? grantor->application.c_str() : "a program");
        context.fail(SystemCallError::kAccessDenied);
        co_return;
      }
    }

    // Empty for a program nothing is kept for, whose recent documents the Open service then keeps
    // nowhere.
    auto application = target->kept ? target->application : std::string();
    auto given = grants;
    auto status = co_await widenSandbox(*target, std::move(grants), asking->application);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setApplication(application.c_str());
    auto listed = context.results().initGiven(static_cast<unsigned>(given.size()));
    for (unsigned index = 0; index < listed.size(); ++index) {
      listed[index].setPath(given[index].path.c_str());
      listed[index].setWrite(given[index].write && !given[index].hidden);
    }
    context.reply();
    co_return;
  }

  // Has a program act on behalf of a Linux guest. See Loader.actFor.
  desktop::base::rpc::Handled actFor(uint64_t caller, desktop::rpc::Loader::ActForContext context) {
    const auto *asking = sessionById(caller);
    if (!asking || !hasScope(*asking, loader::kLinuxScope)) {
      desktop::base::logWarning("%s asked to have a program act for Linux without loader:linux.",
                                asking ? asking->application.c_str() : "A collected session");
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    std::string linux = context.params().getLinux().cStr();
    if (!namesGuest(linux)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto *session = sessionById(context.params().getSession());
    if (!session) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    session->guest = std::move(linux);
    context.reply();
    co_return;
  }

  // Whether a program sees files whole, as it must to offer them as its own. See Loader.sees.
  desktop::base::rpc::Handled sees(uint64_t caller, desktop::rpc::Loader::SeesContext context) {
    namespace view = desktop::filesystem::view;
    const auto *asking = sessionById(caller);
    if (!asking || !hasScope(*asking, loader::kOpenScope)) {
      desktop::base::logWarning("%s asked what a program sees without loader:open.",
                                asking ? asking->application.c_str() : "A collected session");
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    desktop::filesystem::FileView offered;
    offered.full = false;
    for (auto grant : context.params().getGrants()) {
      offered.grants.push_back({grant.getPath().cStr(), grant.getWrite()});
    }
    std::string error;
    if (offered.grants.empty() || !view::checkGrants(offered.grants, error)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    const auto *target = sessionById(context.params().getSession());
    if (!target || target->ended) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    const auto &files = target->permissions.files;
    auto privateTemporary = !files.full && !files.temporary.empty() &&
                            std::ranges::any_of(offered.grants, [](const auto &grant) {
                              return view::holds("/tmp", grant.path);
                            });
    if (privateTemporary || !view::within(offered, files)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    context.reply();
    co_return;
  }

  // Gives a program the caller launched files the caller sees. See library/loader.md#sharing-files.
  desktop::base::rpc::Handled share(uint64_t caller, desktop::rpc::Loader::ShareContext context) {
    const auto *asking = sessionById(caller);
    auto *target = sessionById(context.params().getSession());
    if (!asking || !target || target->ended) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (target->launcherSession != caller) {
      desktop::base::logWarning("%s asked to share files with %s, which it did not launch.",
                                asking->application.c_str(), target->application.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    std::vector<desktop::filesystem::FileGrant> grants;
    auto paths = context.params().getPaths();
    if (paths.size() > loader::kMaximumShared) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    for (auto path : paths) {
      grants.push_back({path.cStr(), true});
    }
    std::string error;
    if (!desktop::filesystem::view::checkGrants(grants, error)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (!desktop::filesystem::view::seenBy(asking->permissions.files, grants)) {
      desktop::base::logWarning("%s asked to share files with %s that it does not see.",
                                asking->application.c_str(), target->application.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    auto status = co_await widenSandbox(*target, std::move(grants), asking->application);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  // Adds `grants` to the views of `target` and of the running programs it launched, directly or
  // through others, that see what it sees, and to what any of them launches from then on. The
  // namespace is told before this answers, so each sees them by the time the caller hears they
  // were given. `giver` names who gave them, for the log.
  desktop::base::Async<SystemCallError>
  widenSandbox(Session &target, std::vector<desktop::filesystem::FileGrant> grants,
               std::string giver) {
    namespace view = desktop::filesystem::view;
    if (grants.empty()) {
      co_return SystemCallError::kSuccess;
    }
    // Copied, since the session may be collected while the namespace is being told.
    auto application = target.application;
    std::vector<uint64_t> widened;
    for (const auto &held : sessions_) {
      auto &session = *held;
      if (session.ended || session.permissions.files.full || !reachedBy(target.id, session)) {
        continue;
      }
      session.permissions.files = view::widen(std::move(session.permissions.files), grants);
      if (!session.authority.full) {
        session.authority.files = view::widen(std::move(session.authority.files), grants);
      }
      widened.push_back(session.id);
    }
    if (widened.empty()) {
      co_return SystemCallError::kSuccess;
    }
    desktop::base::logInfo("%s was given %zu more file%s by %s.", application.c_str(),
                           grants.size(), (grants.size() == 1) ? "" : "s", giver.c_str());

    // Every connection each program holds sees them now; one it makes later is told them as it
    // connects.
    auto status = SystemCallError::kSuccess;
    auto service = co_await connectTo(kNamespaceService, status);
    if (!service.valid()) {
      co_return status;
    }
    desktop::base::rpc::Client transport(executor_, std::move(service),
                                         desktop::rpc::Vfs::kInterfaceId);
    desktop::rpc::Vfs::Client namespaces(transport);
    transport.start();
    for (auto id : widened) {
      auto request = namespaces.extendRequest();
      request.setSession(id);
      auto scopes = request.initGrants(static_cast<unsigned>(grants.size()));
      for (unsigned index = 0; index < grants.size(); ++index) {
        scopes.set(index, view::scopeOf(grants[index]).c_str());
      }
      auto extended = co_await request.send();
      if (!extended.ok() && (status == SystemCallError::kSuccess)) {
        desktop::base::logWarning("The namespace did not widen %s's view: %ld.",
                                  application.c_str(), static_cast<long>(extended.status()));
        status = extended.status();
      }
    }
    transport.stop();
    co_return status;
  }

  // Whether `session` is the program `target` names, or one it launched, directly or through
  // others, each seeing what its launcher sees.
  bool reachedBy(uint64_t target, Session &session) {
    for (auto *step = &session; step;) {
      if (step->id == target) {
        return true;
      }
      if (step->ownView) {
        return false;
      }
      step = sessionById(step->launcherSession);
    }
    return false;
  }

  // Ends every program of one kind so the machine can stop with nothing still writing.
  //
  // Here because only the Loader holds process handles. See services/power.md for where this fits
  // in the shutdown order.
  // `mayEnd` is whether the connection was opened by a session declaring `loader:end`. That comes
  // from the manifest of the session the connection was opened from, not from the message, and the
  // Loader created that session with the process, so it cannot be forged.
  desktop::base::rpc::Handled endPrograms(uint64_t sessionId, bool mayEnd,
                                          desktop::rpc::Loader::EndProgramsContext context) {
    auto *caller = sessionById(sessionId);
    if (!caller || caller->ended || !mayEnd) {
      desktop::base::logWarning("%s asked to end programs without declaring loader:end.",
                                caller ? caller->application.c_str() : "A collected session");
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    auto services = context.params().getScope() == ::ProgramScope::SERVICES;
    auto grace = context.params().getGraceMilliseconds();
    auto initiator = context.params().getInitiator();

    std::vector<std::string> keep;
    for (auto name : context.params().getKeep()) {
      keep.emplace_back(name.cStr());
    }

    endingApps_ = endingApps_ || !services;

    // Identifiers rather than pointers, since everything below suspends and a session can be
    // collected meanwhile. Each is looked up again on every use.
    std::vector<uint64_t> targets;
    std::vector<uint64_t> graceTargets;
    for (const auto &session : sessions_) {
      if (session->ended || (session->id == sessionId) ||
          (static_cast<bool>(session->provided) != services)) {
        continue;
      }

      if (std::find(keep.begin(), keep.end(), session->name) != keep.end()) {
        continue;
      }

      // Marked now rather than when it ends, since it may exit of its own accord during the grace
      // period, and either way its end is this request's doing.
      session->stopped = true;
      targets.push_back(session->id);
      if (session->id != initiator) {
        graceTargets.push_back(session->id);
      }

      // It may have ended already, with its reaper yet to notice.
      if (session->background && session->launched.process.valid()) {
        (void)desktop::base::attentionPost(session->launched.process.handle(), kSignalTerminate);
      }
    }

    auto timer = desktop::base::Timer::create();

    // Polled rather than waited on. Each process already has a reaper waiting on its handle that
    // sets `ended` and releases memory; a second waiter would race it. The interval is short enough
    // not to delay a program that exits promptly.
    auto settle = [&](const std::vector<uint64_t> &waiting,
                      uint64_t milliseconds) -> desktop::base::Async<bool> {
      constexpr uint64_t kSlice = 25;
      for (uint64_t waited = 0; waited < milliseconds; waited += kSlice) {
        auto outstanding = false;
        for (auto id : waiting) {
          const auto *session = sessionById(id);
          outstanding = outstanding || (session && !session->ended);
        }

        if (!outstanding) {
          break;
        }

        timer.setAfter(std::chrono::microseconds(kSlice * 1000),
                       std::chrono::microseconds(kSlice * 1000 / 2));
        co_await desktop::base::Awaitable(executor_, timer.handle());
      }

      co_return true;
    };

    (void)co_await settle(graceTargets, grace);

    uint32_t terminated = 0;
    for (auto id : targets) {
      auto *session = sessionById(id);
      if (!session || session->ended || !session->launched.process.valid()) {
        continue;
      }

      if (id == initiator) {
        desktop::base::logInfo("%s initiated the stop; terminating it.", session->name.c_str());
      } else {
        desktop::base::logInfo("%s did not stop when asked; terminating it.",
                               session->name.c_str());
      }
      session->launched.process.terminate(0);
      ++terminated;
    }

    // Termination does not wait, and memory is only released when the reaper notices. A caller
    // about to flush volumes needs that to have happened.
    if (terminated) {
      (void)co_await settle(targets, kTerminationSettleMilliseconds);
    }

    uint32_t remaining = 0;
    for (auto id : targets) {
      const auto *session = sessionById(id);
      remaining += (session && !session->ended) ? 1 : 0;
    }

    sweep();

    auto counted = static_cast<uint32_t>(targets.size());
    context.results().setEnded(counted - terminated);
    context.results().setTerminated(terminated);
    context.results().setRemaining(remaining);
    desktop::base::logInfo("%u %s ended (%u terminated), %u remaining.", counted,
                           services ? "service(s)" : "app(s)", terminated, remaining);
    context.reply();
    co_return;
  }

  // Asks a running program for attention, or ends it, on behalf of a caller given `loader:signal`,
  // as `kill` names a process by its ID and Activity ends the one selected. The program is found by
  // its process's identity, since that is all a listing gives the caller. See
  // library/loader.md#ending-a-chosen-program.
  desktop::base::rpc::Handled signal(uint64_t sessionId,
                                     desktop::rpc::Loader::SignalContext context) {
    auto process = context.params().getProcess();
    auto events = context.params().getEvents();
    auto end = context.params().getEnd();

    // An ID naming no running program is answered as one whoever asks, since processList already
    // names every process to any program. kill() of a child the caller has collected arrives here,
    // because its C library no longer counts the ID as a child's, and fails as it would elsewhere
    // rather than as a refusal. A process that has ended counts as gone even before its reaper
    // records the end, since the caller may already have collected it.
    Session *target = nullptr;
    for (const auto &session : sessions_) {
      if (!session->ended && (session->processId == process) && session->launched.process.valid()) {
        target = session.get();
      }
    }
    uint32_t signals = 0;
    if (!target || ((desktop::base::objectSignals(target->launched.process.handle(), &signals) ==
                     SystemCallError::kSuccess) &&
                    (signals & desktop::kSignalReady))) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    const auto *caller = sessionById(sessionId);
    if (!caller || caller->ended || !hasScope(*caller, loader::kSignalScope)) {
      const char *named = !caller                       ? "A collected session"
                          : caller->application.empty() ? caller->name.c_str()
                                                        : caller->application.c_str();
      desktop::base::logWarning("%s asked to signal %s without being given loader:signal.", named,
                                target->name.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto asker = caller->application.empty() ? caller->name : caller->application;

    if (events & ~kSignalAttention) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    // Its end would restart the machine, which Power's stop does in order rather than this.
    if (target->essential) {
      if (end || events) {
        desktop::base::logWarning("%s asked to end %s, which is essential; it was refused.",
                                  asker.c_str(), target->name.c_str());
      }
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    // Recorded before the post, since a post that ends it may reach the reaper first.
    constexpr uint32_t kEnding = kSignalInterrupt | kSignalTerminate | kSignalHangUp | kSignalAlarm;
    if (end || (events & kEnding)) {
      target->endedBy = asker;
    }

    auto status = SystemCallError::kSuccess;
    if (end) {
      desktop::base::logInfo("%s ended %s (%llu).", asker.c_str(), target->name.c_str(),
                             static_cast<unsigned long long>(process));
      status = desktop::base::processTerminate(target->launched.process.handle(),
                                               desktop::signalledExitCode(kSignalNumberKill));
    } else if (events) {
      if (events & kEnding) {
        desktop::base::logInfo("%s asked %s (%llu) to stop.", asker.c_str(), target->name.c_str(),
                               static_cast<unsigned long long>(process));
      }
      status = desktop::base::attentionPost(target->launched.process.handle(), events);
    }

    // A process that ended meanwhile is one there was nothing left to signal.
    if ((status != SystemCallError::kSuccess) && (status != SystemCallError::kAccessDenied)) {
      status = SystemCallError::kNotFound;
    }
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  // Places a shared object, and everything it needs, in the requesting process's address space.
  //
  // The same placement and binding as a launch, against the graph kept from launch. The target
  // process is the session the connection was opened from; there is no way to name another.
  //
  // Nothing here calls into the process. The reply lists the initializers of what was placed and
  // the caller runs them, since constructors must run on the caller's stack in its address space.
  desktop::base::rpc::Handled openObject(uint64_t sessionId,
                                         desktop::rpc::Loader::OpenObjectContext context) {
    std::string name = context.params().getName().cStr();
    auto global = context.params().getGlobal();

    auto *session = sessionById(sessionId);
    if (!session || session->ended) {
      context.fail(SystemCallError::kBadFile);
      co_return;
    }

    auto &launched = session->launched;

    // A statically linked program has no graph to add to and no relocations that could reach a new
    // object.
    if (launched.objects.empty() || !launched.libraries) {
      desktop::base::logDebug("%s is statically linked; cannot open %s in it.",
                              session->name.c_str(), name.c_str());
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    // A name containing a slash is a path, as with dlopen elsewhere: the object is the file at that
    // path, not whatever the library directory calls it. Its dependencies are still sonames from
    // that directory; see PathSource.
    //
    // Objects are identified by name, so the same file opened by path and by soname becomes two
    // objects placed twice. Files are not compared, since a Source returns nothing to compare them
    // by.
    std::unique_ptr<MappedImage> file;
    auto byPath = name.find('/') != std::string::npos;
    for (const auto &object : launched.objects) {
      byPath = byPath && (object.path != name);
    }

    if (byPath) {
      auto found = false;
      file = co_await mapFileAt(name, found);
      if (!file) {
        // Nothing at the path is an ordinary answer: programs probe for optional objects with
        // dlopen, as ANGLE looks for libvulkan.so beside its own module before the library
        // directory. A file there that cannot be placed is not.
        if (found) {
          desktop::base::logWarning("%s asked for %s, which could not be mapped.",
                                    session->name.c_str(), name.c_str());
        } else {
          desktop::base::logDebug("%s asked for %s, which is not there.", session->name.c_str(),
                                  name.c_str());
        }
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    }

    // The session may have ended during the walk, leaving `launched` invalid.
    if (session->ended) {
      context.fail(SystemCallError::kBadFile);
      co_return;
    }

    std::optional<PathSource> path;
    if (file) {
      path.emplace(name, *file, *launched.libraries);
    }

    const loader::Source &source =
        path ? static_cast<const loader::Source &>(*path) : *launched.libraries;

    // The rollback point. Everything appended below describes memory that was never mapped, and
    // leaving it in the graph would let a later open bind against a missing object.
    auto before = launched.objects.size();

    size_t added = 0;
    size_t root = 0;
    if (!loader::extendGraph(source, name, global, launched.objects, added, root)) {
      launched.objects.resize(before);
      auto lost = loader::restoreLostFiles();
      desktop::base::logWarning("%s asked for %s, which could not be %s.", session->name.c_str(),
                                name.c_str(), lost ? "read" : "resolved");
      context.fail(lost ? SystemCallError::kUnexpected : SystemCallError::kNotFound);
      co_return;
    }

    auto reserved = launched.image.size();
    try {
      loader::loadAdded(launched.space, launched.process.handle(), images_, launched.objects, added,
                        launched.image, launched.debugged);
    } catch (const std::exception &thrown) {
      launched.objects.resize(before);
      auto lost = loader::restoreLostFiles();
      desktop::base::logWarning("%s asked for %s, which failed to load: %s.", session->name.c_str(),
                                name.c_str(), lost ? "it could not be read" : thrown.what());
      context.fail(lost ? SystemCallError::kUnexpected : desktop::base::errorOf(thrown));
      co_return;
    }

    // Before the reply, so the opener's mprotect reaches them as soon as dlopen returns. loadAdded
    // appended one reservation per object, in order, before any for TLS descriptors.
    giveImage(launched, reserved, launched.objects.size() - added);

    // Kept once the graph holds the object, whose symbol tables are read from this mapping for the
    // life of the process, like the program's own.
    if (file) {
      launched.files.push_back(std::move(file));
    }

    auto base = launched.objects[root].base;

    // Counted before replying, since the caller turns the reply into a handle; an answered open
    // that was not counted could never be balanced by a close.
    ++launched.opened[base];

    auto results = context.results();
    results.setBase(base);

    auto placed = results.initObjects(static_cast<unsigned>(launched.objects.size() - added));
    for (unsigned index = 0; index < placed.size(); ++index) {
      const auto &object = launched.objects[added + index];
      auto entry = placed[index];

      entry.setName(object.name.c_str());
      entry.setBase(object.base);
      entry.setPhdrs(object.placedHeaders());
      entry.setPhdrCount(object.phdrs.size());
      entry.setInitArray(object.initArray ? object.base + object.initArray : 0);
      entry.setInitCount(object.initCount);
      entry.setTlsImageSize(object.tlsImageSize);
      entry.setTlsSize(object.tlsSize);
      entry.setTlsAlign(object.tlsAlign);
      entry.setTlsBias(object.tlsBias);
      entry.setTlsIndex(object.tlsIndex);
      for (size_t i = 0; object.tlsSize && i < object.phdrs.size(); ++i) {
        if (object.phdrs[i].p_type == PT_TLS) {
          entry.setTlsImage(object.base + object.phdrs[i].p_vaddr);
          break;
        }
      }
    }

    desktop::base::logDebug("%s opened %s at %llx, placing %u object(s).", session->name.c_str(),
                            name.c_str(), static_cast<unsigned long long>(base), placed.size());

    context.reply();
    co_return;
  }

  // Releases one reference. The object stays mapped; see loader.capnp.
  // Loader.setCrashHandler: where the calling session's own unhandled exceptions go.
  desktop::base::rpc::Handled
  setCrashHandler(uint64_t sessionId, desktop::rpc::Loader::SetCrashHandlerContext context) {
    auto *session = sessionById(sessionId);
    if (!session || session->ended) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    session->crashHandler = context.paramHandles.handler.take();
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled closeObject(uint64_t sessionId,
                                          desktop::rpc::Loader::CloseObjectContext context) {
    auto *session = sessionById(sessionId);
    if (!session || session->ended) {
      context.fail(SystemCallError::kBadFile);
      co_return;
    }

    auto &opened = session->launched.opened;
    auto found = opened.find(context.params().getBase());
    if (found == opened.end()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (!--found->second) {
      opened.erase(found);
    }

    context.reply();
    co_return;
  }

private:
  // The service the loader provides itself. No manifest declares it, since its provider is this
  // program, which is already running.
  static constexpr const char *kLoaderService = "loader";

  // The scope of `loader` that allows endPrograms.
  static constexpr std::string_view kEndScope = "end";

  // A package manifest is any .json file in the manifest directory, so adding a service means
  // adding a file.
  static bool isManifest(std::string_view name) {
    return name.size() > 5 && name.substr(name.size() - 5) == ".json";
  }

  enum class CatalogState { kBootstrap, kActivating, kInstalled, kRejected };

  // Maps one file reached from the namespace root. mapImage consumes the file handle on both
  // success and failure.
  desktop::base::Async<bool> mapPath(desktop::rpc::Directory::Client &root, std::string_view path,
                                     MappedImage &image) {
    auto opened = co_await desktop::vfs::openPath(executor_, root, path);
    if (!opened.ok() || !opened.file.valid()) {
      desktop::base::logDebug("Walking to %.*s returned %ld.", static_cast<int>(path.size()),
                              path.data(), static_cast<long>(opened.status));
      co_return false;
    }

    image.name = path;
    co_return co_await mapImage(executor_, std::move(opened.file), image);
  }

  // One namespace file, mapped for reading. Null if nothing is at the path or the file fails to
  // map; `found` says whether the walk reached a file.
  //
  // Used by openObject for names that are paths. startFromNamespace does the same walk inline,
  // since it also needs the install's library directory from the same root, and reaching the
  // namespace twice would add a round trip to every launch.
  desktop::base::Async<std::unique_ptr<MappedImage>> mapFileAt(const std::string &path,
                                                               bool &found) {
    found = false;
    auto status = SystemCallError::kSuccess;
    auto service = co_await connectTo(kNamespaceService, status);
    if (!service.valid()) {
      desktop::base::logError("The loader could not reach the namespace: %ld.",
                              static_cast<long>(status));
      co_return nullptr;
    }

    desktop::base::rpc::Client namespaceTransport(executor_, std::move(service),
                                                  desktop::rpc::Vfs::kInterfaceId);
    desktop::rpc::Vfs::Client namespaces(namespaceTransport);
    namespaceTransport.start();

    auto rooted = co_await namespaces.rootRequest().send();
    if (!rooted.ok()) {
      desktop::base::logError("The namespace did not return a root: %ld.",
                              static_cast<long>(rooted.status()));
      namespaceTransport.stop();
      co_return nullptr;
    }

    desktop::base::rpc::Client rootTransport(executor_, rooted.handles.root.take(),
                                             desktop::rpc::Directory::kInterfaceId);
    desktop::rpc::Directory::Client root(rootTransport);
    rootTransport.start();

    std::unique_ptr<MappedImage> file;
    auto opened = co_await desktop::vfs::openPath(executor_, root, path);
    if (!opened.ok() || !opened.file.valid()) {
      desktop::base::logDebug("Walking to %s returned %ld.", path.c_str(),
                              static_cast<long>(opened.status));
    } else {
      found = true;
      file = std::make_unique<MappedImage>();
      file->name = path;
      if (!co_await mapImage(executor_, std::move(opened.file), *file)) {
        file.reset();
      }
    }

    rootTransport.stop();
    namespaceTransport.stop();
    co_return file;
  }

  // The library directory at `path`, mapped once and shared by every process built from it.
  //
  // Kept rather than rebuilt per launch for two reasons. A process keeps its object graph while it
  // runs, and the graph reads symbol tables from these mappings, so the source must outlive the
  // launch. And walking the directory and mapping each file is the slowest part of starting a
  // program from the volume, which later launches from the same install skip.
  //
  // Safe because /Desktop is mounted read-only and sealed (see services/storage.md), so these files
  // cannot change. Only the system's directory is kept this way; bundleLibrariesAt reads a bundle's
  // each launch.
  desktop::base::Async<std::shared_ptr<const loader::Source>>
  librariesAt(desktop::rpc::Directory::Client &root, const std::string &path) {
    if (auto found = librarySources_.find(path); found != librarySources_.end()) {
      co_return found->second;
    }

    desktop::base::traceBegin(kTrace, "walkToLibraries");
    auto opened = co_await desktop::vfs::openPath(executor_, root, path);
    desktop::base::traceEnd(kTrace, "walkToLibraries");
    if (!opened.ok() || !opened.directory.valid()) {
      desktop::base::logDebug("Walking to %s returned %ld.", path.c_str(),
                              static_cast<long>(opened.status));
      co_return nullptr;
    }

    desktop::base::rpc::Client transport(executor_, std::move(opened.directory),
                                         desktop::rpc::Directory::kInterfaceId);
    desktop::rpc::Directory::Client directory(transport);
    transport.start();

    auto source = std::make_shared<NamespaceSource>();
    desktop::base::traceBegin(kTrace, "fillLibraries");
    auto filled = co_await source->fill(executor_, directory, path);
    desktop::base::traceEnd(kTrace, "fillLibraries");
    transport.stop();

    if (!filled) {
      co_return nullptr;
    }

    // Checked again, since filling suspends and another launch may have finished the same walk
    // meanwhile. The first one stored is used; this one's mapping is released with the pointer.
    co_return librarySources_.emplace(path, std::move(source)).first->second;
  }

  // The catalog declaration for `program`, matched ignoring case as the file system matches the
  // program's file, or null for a program no manifest declares, such as a toybox command.
  const loader::Declaration *catalogDeclaration(std::string_view program) const {
    for (const auto &declaration : declarations_) {
      if (desktop::filesystem::sameName(declaration.program, program)) {
        return &declaration;
      }
    }
    return nullptr;
  }

  // The bundle a program in `directory` is inside without being its program: the nearest directory
  // above it that holds a file named after itself, such as /User/Apps/git for
  // /User/Apps/git/libexec/git-core/git-remote-https. False, leaving `bundle` alone, if no
  // directory within kBundleDepth levels does.
  desktop::base::Async<bool> bundleContaining(desktop::rpc::Directory::Client &root,
                                              const std::string &directory, std::string &bundle) {
    auto above = directory;
    for (int level = 0; level < kBundleDepth; ++level) {
      auto slash = above.rfind('/');
      if (!slash || (slash == std::string::npos)) {
        co_return false;
      }
      above.resize(slash);

      auto program = above + above.substr(above.rfind('/'));
      auto opened = co_await desktop::vfs::openPath(executor_, root, program);
      if (opened.ok() && opened.file.valid()) {
        bundle = above;
        co_return true;
      }
    }
    co_return false;
  }

  // Reads the Manifest.json of the bundle at `directory`, whose program is `name`, into
  // `declaration`. A bundle without one leaves it empty, and runs with its launcher's authority.
  // False if the manifest is there but cannot be read, does not parse or asks for more than a
  // bundle may, which fails the launch: running with silently dropped grants would fail later,
  // further from the cause.
  desktop::base::Async<bool> bundleDeclarationAt(desktop::rpc::Directory::Client &root,
                                                 const std::string &directory,
                                                 const std::string &name,
                                                 std::optional<loader::Declaration> &declaration) {
    auto path = directory + '/' + std::string(kBundleManifestName);
    auto opened = co_await desktop::vfs::openPath(executor_, root, path);
    if (opened.status == SystemCallError::kNotFound) {
      co_return true;
    }
    if (!opened.ok() || !opened.file.valid()) {
      desktop::base::logError("%s could not be opened: %ld.", path.c_str(),
                              static_cast<long>(opened.status));
      co_return false;
    }

    MappedImage manifest;
    manifest.name = path;
    if (!co_await mapImage(executor_, std::move(opened.file), manifest)) {
      co_return false;
    }

    std::string error;
    auto text =
        std::string_view(static_cast<const char *>(manifest.payload.data), manifest.payload.size);
    loader::Declaration parsed;
    auto valid = loader::parseManifest(text, parsed, error) &&
                 loader::checkBundleDeclaration(parsed, name, error);
    if (loader::restoreLostFiles()) {
      desktop::base::logError("%s could not be read.", path.c_str());
      co_return false;
    }
    if (!valid) {
      desktop::base::logError("%s is not a bundle manifest: %s.", path.c_str(), error.c_str());
      co_return false;
    }

    declaration = std::move(parsed);

    co_return true;
  }

  // A bundle's Libraries directory at `path`, walked and mapped for this launch only: unlike the
  // system's, it is on a writable volume and can change between launches. `into` is left null when
  // the bundle has no such directory, which is not a failure. False if it is there but cannot be
  // read.
  desktop::base::Async<bool> bundleLibrariesAt(desktop::rpc::Directory::Client &root,
                                               const std::string &path,
                                               std::shared_ptr<const loader::Source> &into) {
    desktop::base::traceBegin(kTrace, "walkToBundleLibraries");
    auto opened = co_await desktop::vfs::openPath(executor_, root, path);
    desktop::base::traceEnd(kTrace, "walkToBundleLibraries");
    if (opened.status == SystemCallError::kNotFound) {
      co_return true;
    }
    if (!opened.ok() || !opened.directory.valid()) {
      desktop::base::logError("%s is not a directory of libraries: %ld.", path.c_str(),
                              static_cast<long>(opened.status));
      co_return false;
    }

    desktop::base::rpc::Client transport(executor_, std::move(opened.directory),
                                         desktop::rpc::Directory::kInterfaceId);
    desktop::rpc::Directory::Client directory(transport);
    transport.start();

    auto source = std::make_shared<NamespaceSource>();
    desktop::base::traceBegin(kTrace, "fillBundleLibraries");
    auto filled = co_await source->fill(executor_, directory, path);
    desktop::base::traceEnd(kTrace, "fillBundleLibraries");
    transport.stop();

    if (!filled) {
      co_return false;
    }

    into = std::move(source);
    co_return true;
  }

  // Lists the files directly in one installed directory. Subdirectories do not name programs or
  // package manifests and are ignored, as the archive's filesIn() ignores deeper descendants.
  desktop::base::Async<bool> listFiles(desktop::rpc::Directory::Client &root, std::string_view path,
                                       std::vector<std::string> &files) {
    auto opened = co_await desktop::vfs::openPath(executor_, root, path);
    if (!opened.ok() || !opened.directory.valid()) {
      desktop::base::logDebug("Walking to %.*s returned %ld.", static_cast<int>(path.size()),
                              path.data(), static_cast<long>(opened.status));
      co_return false;
    }

    desktop::base::rpc::Client transport(executor_, std::move(opened.directory),
                                         desktop::rpc::Directory::kInterfaceId);
    desktop::rpc::Directory::Client directory(transport);
    transport.start();

    for (uint32_t cursor = 0;;) {
      auto request = directory.listRequest();
      request.setCursor(cursor);
      auto listed = co_await request.send();
      if (!listed.ok()) {
        desktop::base::logError("Listing %.*s failed with %ld.", static_cast<int>(path.size()),
                                path.data(), static_cast<long>(listed.status()));
        transport.stop();
        co_return false;
      }

      for (auto entry : listed.results().getEntries()) {
        if (!(entry.getKind() == ::Kind::DIRECTORY)) {
          files.emplace_back(entry.getName().cStr());
        }
      }

      if (!listed.results().getMore()) {
        break;
      }
      cursor = listed.results().getNext();
    }

    transport.stop();
    co_return true;
  }

  // Builds a candidate catalog without changing the active one. Every check is strict because the
  // swap at the end is a one-way trust boundary: a partial install must leave the complete
  // bootstrap catalog in place rather than produce a hybrid of the two.
  desktop::base::Async<bool> readInstalledCatalog(desktop::rpc::Directory::Client &root,
                                                  std::vector<loader::Declaration> &installed) {
    // Both are required parts of an install. Applications are checked against the manifests below;
    // libraries are not read here, so their absence is found now rather than at a later launch.
    std::vector<std::string> applicationFiles;
    std::vector<std::string> toolFiles;
    std::vector<std::string> libraryFiles;
    if (!co_await listFiles(root, kAppsDirectory, applicationFiles) ||
        !co_await listFiles(root, kToolsDirectory, toolFiles) ||
        !co_await listFiles(root, kLibrariesDirectory, libraryFiles)) {
      co_return false;
    }

    std::vector<std::string> manifestFiles;
    if (!co_await listFiles(root, kManifestDirectory, manifestFiles)) {
      co_return false;
    }

    for (const auto &name : manifestFiles) {
      if (!isManifest(name)) {
        continue;
      }

      auto path = std::string(kManifestDirectory) + '/' + name;
      MappedImage manifest;
      if (!co_await mapPath(root, path, manifest)) {
        co_return false;
      }

      loader::Declaration declaration;
      std::string error;
      auto text =
          std::string_view(static_cast<const char *>(manifest.payload.data), manifest.payload.size);
      auto valid = loader::parseManifest(text, declaration, error);
      if (loader::restoreLostFiles()) {
        desktop::base::logError("%s could not be read.", path.c_str());
        co_return false;
      }
      if (!valid) {
        desktop::base::logError("%s is not a manifest: %s.", path.c_str(), error.c_str());
        co_return false;
      }

      auto program = declaration.program;
      auto services = declaration.services;
      if (!loader::addDeclaration(std::move(declaration), installed, error)) {
        desktop::base::logError("%s conflicts with another installed manifest: %s.", path.c_str(),
                                error.c_str());
        co_return false;
      }

      std::string provided;
      for (const auto &service : services) {
        provided += ' ';
        provided += service;
      }

      desktop::base::logDebug("%s declares %s%s%s.", path.c_str(), program.c_str(),
                              provided.empty() ? ", an application" : " providing",
                              provided.c_str());
    }

    std::vector<std::string> serviceFiles;
    if (!co_await listFiles(root, kServicesDirectory, serviceFiles)) {
      co_return false;
    }

    // A program providing services is started from Services; one that only uses them from Apps,
    // an application, or Tools.
    auto holds = [](const std::vector<std::string> &files, const std::string &program) {
      return std::find(files.begin(), files.end(), program) != files.end();
    };
    for (const auto &declaration : installed) {
      auto present = declaration.services.empty() ? (holds(applicationFiles, declaration.program) ||
                                                     holds(toolFiles, declaration.program))
                                                  : holds(serviceFiles, declaration.program);
      if (!present) {
        desktop::base::logWarning("The installed catalog declares %s, but %s does not hold it.",
                                  declaration.program.c_str(),
                                  declaration.services.empty()
                                      ? "neither /Desktop/Apps nor /Desktop/Tools"
                                      : std::string(kServicesDirectory).c_str());
        co_return false;
      }
    }

    // Everything trusted during bootstrap must mean the same thing in the installed catalog.
    // Running instances are kept, so accepting changed authority here would make their manifest
    // depend on whether they started before or after the handover.
    for (const auto &bootstrap : declarations_) {
      auto found = std::find_if(installed.begin(), installed.end(), [&](const auto &candidate) {
        return candidate.program == bootstrap.program;
      });
      if ((found == installed.end()) || (*found != bootstrap)) {
        desktop::base::logWarning(
            "The installed declaration for %s is missing or differs from bootstrap.",
            bootstrap.program.c_str());
        co_return false;
      }
    }

    co_return true;
  }

  // Opens a private connection to the running VFS and adopts a complete installed catalog. This is
  // kept separate from the connection being opened for the original caller, so that caller cannot
  // observe or influence the validation.
  desktop::base::Async<bool> activateSystem(Session &instance) {
    auto pair = desktop::base::Channel::create();
    auto request = instance.provided->connectRequest();
    request.handles.client = std::move(pair.second);
    request.setSession(0);

    auto connected = co_await request.send();
    if (!connected.ok()) {
      desktop::base::logError("Vfs refused the Loader's catalog connection: %ld.",
                              static_cast<long>(connected.status()));
      co_return false;
    }
    desktop::base::rpc::Client namespaceTransport(executor_, std::move(pair.first),
                                                  desktop::rpc::Vfs::kInterfaceId);
    desktop::rpc::Vfs::Client namespaces(namespaceTransport);
    namespaceTransport.start();

    auto rooted = co_await namespaces.rootRequest().send();
    if (!rooted.ok()) {
      desktop::base::logError("The namespace did not return a root to the Loader: %ld.",
                              static_cast<long>(rooted.status()));
      namespaceTransport.stop();
      co_return false;
    }

    desktop::base::Channel rootChannel = rooted.handles.root.take();
    desktop::base::rpc::Client rootTransport(executor_, std::move(rootChannel),
                                             desktop::rpc::Directory::kInterfaceId);
    desktop::rpc::Directory::Client root(rootTransport);
    rootTransport.start();

    std::vector<loader::Declaration> installed;
    auto valid = co_await readInstalledCatalog(root, installed);
    rootTransport.stop();
    namespaceTransport.stop();
    if (!valid) {
      co_return false;
    }

    declarations_.swap(installed);
    desktop::base::logInfo("The Loader adopted %llu package declarations from /Desktop.",
                           static_cast<unsigned long long>(declarations_.size()));
    co_return true;
  }

  // Coalesces every VFS open onto one activation. Closing the held ends wakes waiters on success or
  // failure; the state they observe says which.
  desktop::base::Async<bool> activateIfNeeded(Session &instance) {
    if (catalogState_ == CatalogState::kInstalled) {
      co_return true;
    }
    if (catalogState_ == CatalogState::kRejected) {
      co_return false;
    }
    if (catalogState_ == CatalogState::kActivating) {
      auto signal = desktop::base::Channel::create();
      activationWaiters_.push_back(std::move(signal.first));
      (void)co_await desktop::base::Awaitable(executor_, signal.second.handle());
      co_return catalogState_ == CatalogState::kInstalled;
    }

    catalogState_ = CatalogState::kActivating;
    auto activated = co_await activateSystem(instance);
    catalogState_ = activated ? CatalogState::kInstalled : CatalogState::kRejected;
    activationWaiters_.clear();
    co_return activated;
  }

  // A bare program or service name resolves from the private archive until activation and from the
  // system install afterward. The state changes only after the installed view is fully validated.
  desktop::base::Async<Session *> startNamed(const std::string &name, bool service,
                                             Grants grants = {}, StartOptions options = {},
                                             std::vector<std::string> arguments = {},
                                             std::vector<std::string> environment = {}) {
    if (catalogState_ == CatalogState::kInstalled) {
      // The system's program of a name comes first, an application's and then a tool's, so a
      // bundle named like it is never what the name starts, and any other name goes on to the user
      // volume's bundles. Services come only
      // from the system install. See library/loader.md#application-bundles.
      std::vector<std::string> candidates{
          std::string(service ? kServicesDirectory : kAppsDirectory) + '/' + name};
      if (!service) {
        candidates.push_back(std::string(kToolsDirectory) + '/' + name);
        candidates.push_back(std::string(kInstalledBundles) + '/' + name + '/' + name);
      }
      co_return co_await startFromNamespace(std::move(candidates), service, grants,
                                            std::move(options), std::move(arguments),
                                            std::move(environment));
    }

    co_return startBoot(name.c_str(), service, grants, std::move(options), std::move(arguments),
                        std::move(environment));
  }

  const loader::Declaration *declarationFor(const std::string &service) const {
    for (const auto &declaration : declarations_) {
      for (const auto &name : declaration.services) {
        if (name == service) {
          return &declaration;
        }
      }
    }

    return nullptr;
  }

  // The declaration whose program is `program`, or null.
  const loader::Declaration *declarationOfProgram(const std::string &program) const {
    for (const auto &declaration : declarations_) {
      if (declaration.program == program) {
        return &declaration;
      }
    }

    return nullptr;
  }

  // The session with the given identifier, or null if it has been collected. See Session::id.
  Session *sessionById(uint64_t id) {
    for (const auto &session : sessions_) {
      if (session->id == id) {
        return session.get();
      }
    }

    return nullptr;
  }

  // The running service instance of a program, or null. A linear scan over a few sessions, which is
  // cheaper than maintaining a map and avoids a second place that could remember a collected
  // session.
  //
  // Only a session started as a service has a provider to open connections on. A service's program
  // started by name instead is not the declared instance, so matching it would return a session
  // that cannot accept connections.
  Session *running(const std::string &program) {
    for (const auto &session : sessions_) {
      if (!session->ended && session->provided && (session->name == program)) {
        return session.get();
      }
    }

    return nullptr;
  }

  // How long a crash handler has to end a process it was given before the Loader does. It suspends
  // the process while it captures it, so one that never answers would otherwise leave the process
  // stopped for good.
  static constexpr auto kCrashHandlerDeadline = std::chrono::seconds(30);

  // Decides each exception the session's process raises that its own handler and its debugger
  // passed on. The process's other threads are already suspended (see kernel/exceptions.md).
  //
  // An exception goes to the session's crash handler if it has one, with a process handle that can
  // inspect and end the process but not change it; the handler ends the process by deciding the
  // exception or dropping it. Otherwise it goes the same way to the crash reporter, once that is
  // running (handOver), and failing that the Loader logs where every thread was and ends the
  // process. The kernel adds its own report of the exception as the process ends.
  //
  // Ends when the process does: teardown releases the kernel's end of the channel.
  desktop::base::Task supervise(Session *session) {
    for (;;) {
      auto status =
          co_await desktop::base::Awaitable(executor_, session->supervisor.handle(),
                                            desktop::kSignalReady | desktop::kSignalPeerClosed);

      auto gone = false;
      for (;;) {
        desktop::ExceptionReport report{};
        size_t size = sizeof(report);
        desktop::HandleInfo handles[1];
        size_t count = 1;
        auto read = desktop::base::channelRead(session->supervisor.handle(), &report, &size,
                                               handles, &count);
        if (read != SystemCallError::kSuccess) {
          gone = (read != SystemCallError::kNotReady);
          break;
        }

        auto exception = desktop::ExceptionHandle(static_cast<uint64_t>(handles[0].handle));
        if ((size != sizeof(report)) || (count != 1) ||
            (handles[0].type != desktop::ObjectType::kException)) {
          for (size_t i = 0; i < count; ++i) {
            desktop::base::handleClose(handles[i].handle);
          }
          continue;
        }

        decide(*session, report, exception);
      }

      if (gone || (status != SystemCallError::kSuccess)) {
        break;
      }
    }

    session->supervisor = {};
    session->supervising = false;
  }

  // One exception supervise was offered; see there.
  void decide(Session &session, const desktop::ExceptionReport &report,
              desktop::ExceptionHandle exception) {
    if (session.crashHandler.valid()) {
      // Inspection only: the handler may end the process but not resume it.
      desktop::ExceptionHandle forwarded;
      auto replaced =
          desktop::base::handleReplace(exception,
                                       desktop::HandleRights(desktop::ExceptionRights::kTransfer |
                                                             desktop::ExceptionRights::kObserve),
                                       &forwarded);
      if (replaced == SystemCallError::kSuccess) {
        exception = forwarded;
        try {
          auto process = session.launched.process.duplicate(
              desktop::ProcessRights::kObserve | desktop::ProcessRights::kInspect |
              desktop::ProcessRights::kTerminate | desktop::ProcessRights::kTransfer);
          desktop::Handle handles[2] = {exception, process.handle()};
          if (desktop::base::channelWrite(session.crashHandler.handle(), &report, sizeof(report),
                                          handles, 2) == SystemCallError::kSuccess) {
            process.release();
            executor_.spawn(endLater(session.id));
            return;
          }
        } catch (const std::exception &thrown) {
          desktop::base::logError("Duplicating %s for its crash handler failed: %s.",
                                  session.name.c_str(), thrown.what());
        }
      }

      desktop::base::logWarning("The crash handler of %s could not be given its exception.",
                                session.name.c_str());
    } else if (crashReporterFor(session)) {
      executor_.spawn(handOver(session.id, report, desktop::base::Exception(exception)));
      return;
    }

    describeCrash(session, report);
    desktop::base::exceptionResolve(exception, desktop::ExceptionResolution::kTerminate);
  }

  // Whether `session` was launched by a running process of the same application, as a browser
  // launches its renderers: the launcher sees it end and says what that means itself, so the crash
  // reporter shows nothing of its crash. See services/crashreporter.md#helpers.
  bool helping(const Session &session) {
    const auto *launcher = session.launcherSession ? sessionById(session.launcherSession) : nullptr;
    return launcher && !launcher->ended && (launcher->application == session.application);
  }

  // The crash reporter's session if it is running and is not `session`, whose crash it would wait
  // for. It is never started for a crash: what a start opens and loads may be what crashed. See
  // services/crashreporter.md#what-the-loader-sends.
  Session *crashReporterFor(const Session &session) {
    const auto *declaration = declarationFor(kCrashReporterService);
    auto *service = declaration ? running(declaration->program) : nullptr;
    return (service && (service != &session)) ? service : nullptr;
  }

  // A connection to the crash reporter, shared with each call in flight, since destroying a client
  // a call still waits on resumes the call into freed memory.
  struct CrashReporterConnection {
    CrashReporterConnection(desktop::base::Executor &executor, desktop::base::Channel channel,
                            uint64_t session)
        : transport(executor, std::move(channel), desktop::rpc::CrashReporter::kInterfaceId),
          client(transport), session(session) {
      transport.start();
    }

    desktop::base::rpc::Client transport;
    desktop::rpc::CrashReporter::Client client;

    // The instance it reaches.
    uint64_t session;
  };

  // Gives the crash reporter one exception supervise was offered, with handles that can inspect
  // and end the process but not resume or change it, as a crash handler is given them. Logs and
  // ends it here if the service cannot be reached.
  desktop::base::Task handOver(uint64_t sessionId, desktop::ExceptionReport report,
                               desktop::base::Exception exception) {
    auto *session = sessionById(sessionId);
    if (!session || session->ended) {
      co_return;
    }

    // Opened again for an instance started since, as one is after the last ended.
    auto *instance = crashReporterFor(*session);
    if (crashReporter_ && (!instance || (crashReporter_->session != instance->id) ||
                           crashReporter_->transport.finished())) {
      crashReporter_.reset();
    }
    if (!crashReporter_ && instance) {
      auto instanceId = instance->id;
      auto status = SystemCallError::kSuccess;
      auto channel = co_await connectTo(kCrashReporterService, status);
      session = sessionById(sessionId);
      if (!session || session->ended) {
        co_return;
      }
      if (channel.valid() && !crashReporter_) {
        crashReporter_ =
            std::make_shared<CrashReporterConnection>(executor_, std::move(channel), instanceId);
      }
    }

    if (auto connection = crashReporter_) {
      try {
        exception.replace(desktop::ExceptionRights::kTransfer | desktop::ExceptionRights::kObserve);
        auto process = session->launched.process.duplicate(
            desktop::ProcessRights::kObserve | desktop::ProcessRights::kInspect |
            desktop::ProcessRights::kTerminate | desktop::ProcessRights::kTransfer |
            desktop::ProcessRights::kDuplicate);

        auto request = connection->client.crashedRequest();
        request.handles.exception = std::move(exception);
        request.handles.process = std::move(process);
        request.setReport(
            capnp::Data::Reader(reinterpret_cast<const uint8_t *>(&report), sizeof(report)));
        request.setProgram(session->name.c_str());
        request.setPath(session->launched.path.c_str());
        request.setSession(sessionId);
        request.setService(session->provided != nullptr);
        request.setHelper(helping(*session));

        // The reporter bounds how long it holds the process, except for a debugger it hands the
        // crash to, so the Loader sets no deadline as it does for a launcher's crash handler.
        auto name = session->name;
        auto taken = co_await request.send();
        if (!taken.ok()) {
          // The handles closed with the request or in the service, which passes the exception
          // on: the kernel ends the process and logs its own report.
          desktop::base::logWarning("The crash reporter could not take a crash of %s: %ld.",
                                    name.c_str(), static_cast<long>(taken.status()));
          if (crashReporter_ == connection) {
            crashReporter_.reset();
          }
        }
        co_return;
      } catch (const std::exception &thrown) {
        desktop::base::logError("Giving the crash reporter a crash of %s failed: %s.",
                                session->name.c_str(), thrown.what());
      }
    }

    describeCrash(*session, report);
    if (exception.valid()) {
      desktop::base::exceptionResolve(exception, desktop::ExceptionResolution::kTerminate);
    }
  }

  // Ends a process its crash handler has not ended within kCrashHandlerDeadline.
  desktop::base::Task endLater(uint64_t sessionId) {
    auto timer = desktop::base::TimerRef::create();
    timer.setAfter(kCrashHandlerDeadline);
    co_await desktop::base::Awaitable(executor_, timer.handle());

    auto *session = sessionById(sessionId);
    if (session && !session->ended && session->launched.process.valid()) {
      desktop::base::logWarning("The crash handler of %s did not end it; ending it.",
                                session->name.c_str());
      session->launched.process.terminate(-1);
    }
  }

  // Logs where each of the process's threads was when one raised an exception nothing handled, by
  // the labels the kernel's fault reports use, for tools/faults.py and a person reading the log.
  void describeCrash(const Session &session, const desktop::ExceptionReport &report) {
    auto process = session.launched.process.handle();

    // Every labelled reservation, in a few batches, to name each program counter.
    std::vector<desktop::RegionEntry> regions;
    for (uintptr_t after = 0;;) {
      desktop::RegionEntry batch[desktop::kMaxRegionBatch];
      size_t count = desktop::kMaxRegionBatch;
      if (desktop::base::processRegions(process, after, batch, &count) !=
          SystemCallError::kSuccess) {
        break;
      }
      regions.insert(regions.end(), batch, batch + count);
      if (count < desktop::kMaxRegionBatch) {
        break;
      }
      after = batch[count - 1].start + batch[count - 1].size;
    }

    auto where = [&regions](uint64_t address) {
      for (const auto &region : regions) {
        if ((address >= region.start) && (address < region.start + region.size)) {
          char text[sizeof(region.label) + 32];
          snprintf(text, sizeof(text), " in %s+0x%llx", region.label,
                   static_cast<unsigned long long>(address - region.base));
          return std::string(text);
        }
      }
      return std::string();
    };

    desktop::base::logWarning(
        "%s (process %llu) raised an exception nothing handled, at pc %#llx%s.",
        session.name.c_str(), static_cast<unsigned long long>(report.processId),
        static_cast<unsigned long long>(report.pc), where(report.pc).c_str());

    // Raised by a fault's handler: the C library passes on the fault's program counter and address
    // (faultBeingHandled in <base/signal.h>).
    if ((report.type == desktop::ExceptionType::kSoftware) && report.data[0]) {
      desktop::base::logWarning(
          "  from a handler for a fault at pc %#llx%s, address %#llx%s",
          static_cast<unsigned long long>(report.data[0]), where(report.data[0]).c_str(),
          static_cast<unsigned long long>(report.data[1]), where(report.data[1]).c_str());
    }

    desktop::ThreadListEntry threads[16];
    size_t count = 16;
    if (desktop::base::threadList(report.processId, 0, threads, &count) !=
        SystemCallError::kSuccess) {
      return;
    }

    for (size_t i = 0; i < count; ++i) {
      auto id = threads[i].id;

      // The thread's name, quoted, if it was given one.
      std::string named;
      if (threads[i].name[0]) {
        named = std::string(" \"") + threads[i].name + "\"";
      }

      desktop::ThreadHandle thread;
      desktop::ThreadGeneralState state;
      if (desktop::base::processThread(process, id, desktop::ThreadRights::kReadState, &thread) !=
          SystemCallError::kSuccess) {
        continue;
      }

      // A thread still on its way to stopping cannot be read yet.
      auto read = desktop::base::threadReadState(thread, desktop::ThreadStateKind::kGeneral, &state,
                                                 sizeof(state));
      desktop::base::handleClose(thread);
      if (read != SystemCallError::kSuccess) {
        desktop::base::logWarning("  thread %llu%s: still running",
                                  static_cast<unsigned long long>(id), named.c_str());
        continue;
      }

#if defined(__x86_64__)
      uint64_t pc = state.rip;
      uint64_t sp = state.rsp;
#elif defined(__aarch64__)
      uint64_t pc = state.pc;
      uint64_t sp = state.sp;
#endif
      desktop::base::logWarning("  thread %llu%s%s: pc %#llx%s, sp %#llx%s",
                                static_cast<unsigned long long>(id), named.c_str(),
                                (id == report.threadId) ? " (raised it)" : "",
                                static_cast<unsigned long long>(pc), where(pc).c_str(),
                                static_cast<unsigned long long>(sp), where(sp).c_str());
    }
  }

  // Waits for one program to end and releases its resources.
  //
  // Runs on the service's executor, so the loader keeps answering calls while waiting, which it
  // must, since the programs being waited on are its callers. A process is signaled once, so this
  // wakes once.
  desktop::base::Task reap(Session *session) {
    auto status = co_await desktop::base::Awaitable(executor_, session->launched.process.handle());

    long code = -1;
    if (status != SystemCallError::kSuccess) {
      desktop::base::logError("Waiting for %s failed with %ld.", session->name.c_str(),
                              static_cast<long>(status));
    } else {
      // Caught here: this is a detached task, whose promise sends an escaped exception to
      // std::terminate.
      try {
        code = session->launched.process.exitCode();
      } catch (const std::exception &thrown) {
        desktop::base::logError("Reading the exit code of %s failed: %s.", session->name.c_str(),
                                thrown.what());
      }
    }

    desktop::base::logDebug("%s exited with code %ld.", session->name.c_str(), code);

    // Release the memory. The reservations are the process's address space, and closing the last
    // handle to one frees every page in it. Safe only now that the process has ended.
    //
    // Replaced wholesale rather than closed piecemeal, so the destructors release everything and
    // nothing here can throw.
    session->launched = Launched();

    // Neither loop is touched. Each holds a reference to the object driving it and is still
    // suspended on a channel whose far end just closed with the process; destroying either before
    // it notices would leave a coroutine to resume into freed memory. sweep() collects them once
    // they have noticed.
    //
    // Marked first, so the next open does not hand a caller to an ended process.
    session->ended = true;

    serviceEnded(*session, code);
  }

  // How a program ended, for the log.
  static std::string describeEnd(long code) {
    char text[48];
    if (auto signal = desktop::exitSignal(code)) {
      snprintf(text, sizeof(text), "was ended by signal %d", signal);
    } else {
      snprintf(text, sizeof(text), "exited with code %ld", code);
    }
    return text;
  }

  // Decides what a service's end means once its process has ended. The Loader ending it, or a
  // service exiting with code zero, means nothing: it is started again when next opened. An
  // essential service restarts the machine. One a program asked to end through Loader.signal is
  // started again at once if it starts at boot, and otherwise by its next open. Anything else is a
  // failure: a boot service is started again after a delay, any other by its next open, until it
  // fails too often. See library/loader.md#when-a-service-ends.
  void serviceEnded(Session &session, long code) {
    if (!session.provided || session.stopped) {
      return;
    }

    auto &state = programState(session.name);
    if (session.essential) {
      state.withdrawn = true;
      executor_.spawn(restartMachine(session.name, code));
      return;
    }

    // Nothing is started again while the machine restarts. A service failing then is likely to be
    // failing because of what ended.
    if (restarting_ || !code) {
      return;
    }

    if (!session.endedBy.empty()) {
      const auto *declaration = declarationOfProgram(session.name);
      auto boot = declaration && declaration->startAtBoot;
      desktop::base::logInfo("%s %s, as %s asked; it is started again %s.", session.name.c_str(),
                             describeEnd(code).c_str(), session.endedBy.c_str(),
                             boot ? "now" : "when next opened");
      if (boot) {
        executor_.spawn(startServiceAfter(declaration->services.front(), {}));
      }
      return;
    }

    auto now = desktop::base::MonotonicClock::now().time_since_epoch();
    if (!state.failures.record(now)) {
      state.withdrawn = true;
      desktop::base::logError(
          "%s %s, failing %zu times within %lld seconds; it is not started "
          "again until the machine restarts.",
          session.name.c_str(), describeEnd(code).c_str(), Failures::kLimit,
          static_cast<long long>(
              std::chrono::duration_cast<std::chrono::seconds>(Failures::kWindow).count()));
      return;
    }

    const auto *declaration = declarationOfProgram(session.name);
    if (!declaration || !declaration->startAtBoot) {
      desktop::base::logWarning("%s %s; it is started again when next opened.",
                                session.name.c_str(), describeEnd(code).c_str());
      return;
    }

    auto delay = state.failures.delay();
    desktop::base::logWarning(
        "%s %s; starting it again in %lld ms.", session.name.c_str(), describeEnd(code).c_str(),
        static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(delay).count()));
    executor_.spawn(startServiceAfter(declaration->services.front(), delay));
  }

  // Starts a boot service again once `delay` has passed, unless something opened it meanwhile.
  desktop::base::Task startServiceAfter(std::string name, std::chrono::nanoseconds delay) {
    auto timer = desktop::base::TimerRef::create();
    timer.setAfter(delay);
    co_await desktop::base::Awaitable(executor_, timer.handle());

    if (restarting_) {
      co_return;
    }

    auto status = SystemCallError::kSuccess;
    auto opened = co_await connectTo(name, status);
    if (!opened.valid()) {
      desktop::base::logWarning("%s could not be started again: %ld.", name.c_str(),
                                static_cast<long>(status));
    }
  }

  // Restarts the machine because an essential service ended. Power's ordered sequence ends the
  // apps, flushes the volumes and prepares the devices first; the Loader restarts the machine
  // itself if Power cannot be reached or reports failure, or has not restarted it within
  // kOrderedRestartDeadline. See library/loader.md#when-a-service-ends.
  desktop::base::Task restartMachine(std::string program, long code) {
    if (restarting_) {
      co_return;
    }
    restarting_ = true;

    desktop::base::logError("%s, which the machine cannot run without, %s. Restarting the machine.",
                            program.c_str(), describeEnd(code).c_str());

    executor_.spawn(restartAfter(kOrderedRestartDeadline));

    auto status = SystemCallError::kSuccess;
    auto service = co_await connectTo(kPowerService, status);
    if (!service.valid()) {
      desktop::base::logError("Power could not be reached to restart in order (%ld); restarting "
                              "now.",
                              static_cast<long>(status));
      resetMachine();
      co_return;
    }

    desktop::base::rpc::Client transport(executor_, std::move(service),
                                         desktop::rpc::Power::kInterfaceId);
    desktop::rpc::Power::Client power(transport);
    transport.start();

    // Replies only on failure, since on success the machine restarts first.
    auto reason = program + " ended";
    auto request = power.restartRequest();
    request.setReason(reason.c_str());
    auto reply = co_await request.send();
    transport.stop();

    // A stop already under way finishes as it began, so a machine shutting down still powers off.
    // The deadline restarts it if that stop leaves it running.
    if (reply.status() == SystemCallError::kNotReady) {
      desktop::base::logInfo("A stop was already under way; leaving the machine to it.");
      co_return;
    }

    desktop::base::logError("Power did not restart the machine (%ld); restarting now.",
                            static_cast<long>(reply.status()));
    resetMachine();
  }

  // The ordered restart's deadline.
  desktop::base::Task restartAfter(std::chrono::nanoseconds deadline) {
    auto timer = desktop::base::TimerRef::create();
    timer.setAfter(deadline);
    co_await desktop::base::Awaitable(executor_, timer.handle());

    desktop::base::logError(
        "The machine did not restart in order within %lld seconds; restarting "
        "now.",
        static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(deadline).count()));
    resetMachine();
  }

  // Restarts the machine with what the kernel can do itself, flushing nothing. Returns only if that
  // failed.
  void resetMachine() {
    auto status = desktop::base::systemPower(desktop::base::systemHandle(),
                                             desktop::SystemPowerAction::kReset);
    desktop::base::logError("The machine could not be restarted: %ld.", static_cast<long>(status));
  }

  // Collects finished sessions and connections. A session needs both conditions, since the process
  // ending and its loops noticing happen at different times, and only the latter makes them safe
  // to destroy.
  //
  // A server also waits for its calls: a launch or an open can still be waiting on another program
  // after its caller has gone, in a handler of the per-caller front destroyed with the server.
  void sweep() {
    auto over = [](const auto &server) { return server.finished() && server.idle(); };

    std::erase_if(local_,
                  [&over](const Connection &connection) { return over(*connection.server); });

    std::erase_if(registries_,
                  [&over](const Registry &registry) { return over(*registry.server); });

    std::erase_if(sessions_, [&over](const std::unique_ptr<Session> &session) {
      if (!session->ended || session->supervising || !over(*session->server)) {
        return false;
      }

      if (session->transport && !session->transport->finished()) {
        return false;
      }

      // Erasing the session closes its channel ends. Neither has been read since the far ends
      // closed.
      desktop::base::logDebug("Collected the session of %s.", session->name.c_str());
      return true;
    });
  }

  // One connection to the loader's own Loader interface. The server owns the channel; the service
  // it routes to is declared first so it is destroyed last.
  struct Connection {
    std::unique_ptr<ConnectionLoader> service;
    std::unique_ptr<desktop::rpc::Loader::Server> server;
  };

  // One registry connection from connect, laid out like Connection for the same reasons.
  struct Registry {
    std::unique_ptr<SessionRegistry> service;
    std::unique_ptr<desktop::rpc::ServiceRegistry::Server> server;
  };

  // What the Loader keeps about a program the manifests declare as a service, across its
  // instances. Kept for the life of the Loader, one per program, so a reference to one stays valid.
  struct ProgramState {
    explicit ProgramState(desktop::base::Executor &executor) : starting(executor) {}

    // Held while deciding whether to start an instance and starting it; see connectTo.
    desktop::base::AsyncMutex starting;

    Failures failures;

    // Not started again until the machine restarts: it failed too often, or it was essential and
    // is restarting the machine.
    bool withdrawn = false;
  };

  ProgramState &programState(const std::string &program) {
    return programs_.try_emplace(program, executor_).first->second;
  }

  desktop::base::Executor &executor_;
  const Archive &archive_;
  std::vector<loader::Declaration> declarations_;
  std::vector<std::unique_ptr<Session>> sessions_;
  std::map<std::string, ProgramState> programs_;

  // Set once an essential service has ended, after which nothing is started again.
  bool restarting_ = false;

  // Whether the machine has begun to stop, as Power has asked for every app to end. It stays set if
  // the machine then fails to, since the apps have ended either way.
  bool endingApps_ = false;

  // Never reused, so a connection's ID refers either to the session it was opened from or to
  // nothing.
  uint64_t lastSessionId_ = 0;

  // Keyed by the path they were walked from. See librariesAt.
  std::map<std::string, std::shared_ptr<const loader::Source>> librarySources_;

  // The base each program and library file is placed at in every process, from windows chosen at
  // random unless the boot option aslr=0 asks for the same layout every time. See
  // library/address-randomization.md.
  loader::ImageRegistry images_{desktop::base::commandLineOption("aslr") != "0"};
  CatalogState catalogState_ = CatalogState::kBootstrap;
  std::vector<desktop::base::Channel> activationWaiters_;

  // Empty when nothing is traced, the usual case, which costs a launch one comparison.
  std::string traceRequest_;

  // Empty when the command line requested no level, the usual case; the system.log settings apply.
  std::string logRequest_;

  // The requested file, absent when the command line did not ask to keep the log.
  std::optional<std::string> keepLog_;

  // What the initial program starts with, which a program opened as itself starts with too.
  std::vector<std::string> initialEnvironment_;

  // Connections to the loader's own Loader interface, kept here since nothing else owns them.
  // Collected when their loops end, which happens when the process that opened them exits.
  std::vector<Connection> local_;
  std::vector<Registry> registries_;

  // The crash reporter, once a crash has needed it; dropped when it ends. See handOver.
  std::shared_ptr<CrashReporterConnection> crashReporter_;
};

// Defined out of line because each forwards to the loader with a session attached. None is a
// coroutine; the functions they hand the context to are.
desktop::base::rpc::Handled SessionRegistry::open(OpenContext context) {
  if (bootstrap_) {
    context.fail(SystemCallError::kAccessDenied);
    return {};
  }

  return loader_.openService(session_, std::move(context));
}

desktop::base::rpc::Handled SessionRegistry::connect(ConnectContext context) {
  loader_.connectRegistry(session_, context.paramHandles.registry.take());
  co_return;
}

desktop::base::rpc::Handled ConnectionLoader::launch(LaunchContext context) {
  return loader_.launch(session_, std::move(context));
}

desktop::base::rpc::Handled ConnectionLoader::openObject(OpenObjectContext context) {
  return loader_.openObject(session_, std::move(context));
}

desktop::base::rpc::Handled ConnectionLoader::closeObject(CloseObjectContext context) {
  return loader_.closeObject(session_, std::move(context));
}

desktop::base::rpc::Handled ConnectionLoader::endPrograms(EndProgramsContext context) {
  return loader_.endPrograms(session_, mayEnd_, std::move(context));
}

desktop::base::rpc::Handled ConnectionLoader::signal(SignalContext context) {
  return loader_.signal(session_, std::move(context));
}

desktop::base::rpc::Handled ConnectionLoader::setCrashHandler(SetCrashHandlerContext context) {
  return loader_.setCrashHandler(session_, std::move(context));
}

desktop::base::rpc::Handled ConnectionLoader::widen(WidenContext context) {
  return loader_.widen(session_, std::move(context));
}

desktop::base::rpc::Handled ConnectionLoader::share(ShareContext context) {
  return loader_.share(session_, std::move(context));
}

desktop::base::rpc::Handled ConnectionLoader::sees(SeesContext context) {
  return loader_.sees(session_, std::move(context));
}

desktop::base::rpc::Handled ConnectionLoader::actFor(ActForContext context) {
  return loader_.actFor(session_, std::move(context));
}

int run() {
  // Before this program's first log line, so a run requesting more output also gets the archive
  // mapping lines.
  auto request = parseCommandLine(desktop::base::commandLine());
  if (request.log) {
    desktop::base::setLogThreshold(request.log->c_str());
  }

  Archive archive;

  // The one failure the loader cannot recover from: without the archive there is nothing to start
  // and nobody to report to.
  try {
    archive = mapArchive();
  } catch (const std::exception &thrown) {
    desktop::base::logWarning("No boot archive: %s.", thrown.what());
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  // Before any file but the archive, whose pages are all in memory, is read.
  loader::watchFiles();

  LoaderService service(executor, archive);
  service.readManifests();

  BootConfiguration configuration;
  if (!readBootConfiguration(archive, configuration)) {
    return 1;
  }

  // Before anything is started, so the loader's spans cover the first launch as well.
  //
  // The command line overrides the setting: the setting is the install's default and the command
  // line is a one-off request. An empty value counts: `trace=` turns off tracing for an install
  // that traces.
  service.setTraceCategories(request.trace.value_or(configuration.traceCategories));
  service.setLogSpecification(request.log.value_or(std::string()));
  service.setKeepLog(request.keepLog);

  executor.spawn(service.bootstrap(std::move(configuration.initialProgram),
                                   std::move(configuration.environment)));
  executor.spawn(service.trimUnderPressure());

  // Never returns. The loader outlives everything it starts, since a program can ask it for
  // something at any time.
  //
  // For that reason each session cleans itself up rather than being cleaned up on exit: a process
  // that exits has its memory released by the coroutine watching it, and its session is collected
  // at the next launch.
  //
  // Nothing calls stop(), so this returns only if the loop fails.
  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
} // namespace
} // namespace desktop::loader

int main(int, char *[], char *[]) { return desktop::loader::run(); }
