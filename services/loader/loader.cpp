/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Loader
 *   Desktop Loader
 **********************************************************/
#include "dynamic.h"
#include "image.h"
#include "manifest.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system.h>
#include <base/system/system.h>
#include <base/system/trace.h>
#include <base/thread.h>
#include <base/timer.h>
#include <base/trace.h>
#include <base/vfs.h>
#include <base/vmar.h>
#include <desktop/types.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/name.h>
#include <loader.rpc.h>
#include <map>
#include <memory>
#include <optional>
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
namespace {

using desktop::SystemCallError;

constexpr std::string_view kAppsDirectory = "/Desktop/Apps";
constexpr std::string_view kServicesDirectory = "/Desktop/Services";
constexpr std::string_view kPackageManifestDirectory = "/Desktop/Manifests/Packages";
constexpr std::string_view kBootConfiguration = desktop::settings::archived::kBootDomain;

// What a program's libraries are kept in, relative to the directory tree it was found in. The
// archive lays them out this way and so does a volume, which is what lets one rule serve both.
constexpr std::string_view kLibrariesDirectory = "/Desktop/Libraries";

// The namespace, which is how a program off a volume is reached. Opened through the loader's own
// service registry: it is the registry, so there is no bootstrap problem here, only the ordering
// one -- everything that has to exist before a volume can be mounted comes out of the archive.
constexpr const char *kNamespaceService = "vfs";

// The directory of devices. The loader opens it for one call and one only: having mounted the
// system volume, it is the only program that knows the moment has come when a driver can be read
// off it, and rescan is how it says so.
constexpr const char *kDeviceService = "devices";

// And what the libraries directory of an install is called, which is the last component of
// kLibrariesDirectory and is what a namespace path is built from.
constexpr std::string_view kLibrariesName = "Libraries";

constexpr size_t kPageSize = 0x1000;

// How long endPrograms waits after terminating a program for its reaper to give the memory back.
// Terminating does not wait, and a caller about to flush volumes wants nothing still mapped.
constexpr uint64_t kTerminationSettleMilliseconds = 2000;

// What the loader's spans are filed under. Named here because every call site below spells it.
constexpr auto kTrace = desktop::TraceCategory::kLoader;

// Names the phase a failure came out of, and passes the failure on.
//
// The wrappers say what went wrong -- an errno turned back into the exception the kernel raised --
// and nothing about where, which for a loader is half the answer: "the request was out of bounds"
// means one thing reserving an image and another handing over a stack. This is what puts the two
// together, and is what the printf beside each failed call used to be.
//
// One level only, in buildProcess below. The format failures deeper down already name the object
// and the segment where they are raised, so a second line naming the phase is all a failure needs.
template <typename Work> auto phase(const char *name, Work work) {
  try {
    return work();
  } catch (const std::exception &thrown) {
    desktop::base::logError("%s failed: %s.", name, thrown.what());
    throw;
  }
}

// The boot archive, mapped where this process can read it, and the pages it is named by. Both are
// kept: the mapping is for reading headers, and the pageset is what segments are mapped out of into
// the processes being built.
//
// The reservation is kept for the same reason anything holds one -- it is the mapping, rather than
// something the mapping outlives -- and it is never released, because there is no moment when the
// loader is finished with the archive.
struct Archive {
  desktop::base::Pageset pageset;
  desktop::base::Vmar vmar;
  const void *base = nullptr;
  size_t size = 0;
  desktop::BootArchive reader;
};

Archive mapArchive() {
  Archive archive;

  size_t extent = 0;
  desktop::PagesetHandle pages;
  desktop::base::check(desktop::base::pagesetBootArchive(&pages, &extent));
  archive.pageset = desktop::base::Pageset(desktop::base::PagesetRef(pages, extent));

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

// What the boot loader was handed, as one string.
//
// The loader is the one program that cannot be told anything through its environment -- the kernel
// starts it and hands it none -- so this is where a request meant for this boot arrives, and
// putting it in the environment of everything the loader builds is what makes it reach the rest of
// the system. See library/commandline.md.
std::string commandLine() {
  size_t length = 0;
  if (desktop::base::systemCommandLine(nullptr, 0, &length) != SystemCallError::kSuccess) {
    return {};
  }

  std::string line(length + 1, '\0');
  size_t reported = 0;
  if (desktop::base::systemCommandLine(line.data(), line.size(), &reported) !=
      SystemCallError::kSuccess) {
    return {};
  }

  line.resize(length);
  return line;
}

// The words on it the loader gives meaning to. Both are optional and both are distinguishable from
// empty, because an empty one means something: `trace=` is how a run says to trace nothing over an
// install whose system.boot settings trace everything.
struct BootRequest {
  std::optional<std::string> log;
  std::optional<std::string> trace;
};

// A word that is not `key=value`, and a key that is not one of these, is passed over rather than
// refused. The line is where a person types, and a machine that would not boot over a word it did
// not recognise is the wrong answer to a typo -- and the wrong answer, too, to a key some later
// part of the system claims for itself.
BootRequest parseCommandLine(std::string_view line) {
  BootRequest request;

  for (size_t at = 0; at < line.size();) {
    auto end = line.find_first_of(" \t", at);
    if (end == std::string_view::npos) {
      end = line.size();
    }

    auto word = line.substr(at, end - at);
    at = end + 1;

    auto equals = word.find('=');
    if (equals == std::string_view::npos) {
      continue;
    }

    auto key = word.substr(0, equals);
    auto value = word.substr(equals + 1);

    if (key == "log") {
      request.log = std::string(value);
    } else if (key == "trace") {
      request.trace = std::string(value);
    }
  }

  return request;
}

// What the loader starts once the system volume is mounted.
//
// A setting rather than a constant here, because what boots is a property of an install and not
// of the loader: the same loader runs whatever the install in front of it names. Read out of the
// archive's copy of the system.boot schema, which readInstalledCatalog has already required to
// match the volume's byte for byte -- so this answers the same on either side of the handover,
// which is what lets the name be resolved against the install rather than against the archive.
struct BootConfiguration {
  std::string initialProgram;
  std::vector<std::string> environment;

  // What to trace, in the syntax base::traceParseCategories takes. Applied to the loader itself and
  // passed to everything it builds, which is what makes one key in one file reach every process.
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

  // Optional and a string: absent, empty and "none" all mean that nothing is traced.
  if (auto *requested = settings.if_contains("traceCategories")) {
    if (auto *text = requested->if_string()) {
      into.traceCategories = text->c_str();
    }
  }

  // And what it starts with, which is optional: a program that reaches everything it needs through
  // its handles wants nothing here, and a shell wants where its commands, its home and its terminal
  // are. Absent and empty mean the same thing, since a process is entitled to an empty environment.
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
    return true;
  }

  const char *describe() const override { return "The boot archive"; }

private:
  const Archive &archive_;
  std::string_view directory_;
};

// A directory of the namespace as a source of images.
//
// Materialised rather than looked up when asked: every file in the directory is opened and mapped
// before a graph is resolved, because resolving one is straight-line code and reaching a namespace
// is a message per component. A libraries directory holds a handful of files, so what this costs is
// a handful of mappings -- and a mapping of a file is demand paged, so the pages nothing reads cost
// nothing at all.
// One image of the namespace, mapped where this process can read it.
//
// Held by pointer wherever there are several, because a Located handed out of one names the pageset
// it holds.
struct MappedImage {
  std::string name;
  loader::Payload payload;
  desktop::base::Pageset pages;
  desktop::base::Vmar reservation;
};

// Maps one, which is what File.map is for: the pageset that comes back is the one the file system
// keeps that file's pages in, so this mapping and the read-execute segments the process ends up
// with are windows onto the same pages. Nothing is copied anywhere, and nothing is read until the
// relocations or the first instruction reach it.
desktop::base::Async<bool> mapImage(desktop::base::Executor &executor,
                                    desktop::ChannelHandle channel, MappedImage &into);

// One file of the namespace, standing in for the install's library directory while an object named
// by a path is bound.
//
// The path answers with the file somebody walked to, and every other name -- which is every
// DT_NEEDED beneath it -- with whatever the library directory holds. A shared object's dependencies
// are sonames however the object itself was named, so there is nothing else the second half could
// be. describe() is the library directory's for the same reason: the path itself cannot miss, this
// having been built around a file already mapped, so a name this fails to find is always a soname.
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
    return true;
  }

  const char *describe() const override { return libraries_.describe(); }

private:
  const std::string &path_;
  const MappedImage &file_;
  const loader::Source &libraries_;
};

class NamespaceSource : public loader::Source {
public:
  bool find(const std::string &name, loader::Located &into) const override {
    for (const auto &file : files_) {
      if (desktop::filesystem::sameName(file->name, name)) {
        into.payload = file->payload;
        into.pages = file->pages;
        return true;
      }
    }

    return false;
  }

  const char *describe() const override { return where_.c_str(); }

  // Opens every file of `directory` and maps it. False if the directory could not be listed; a file
  // that will not map is reported and left out, because a libraries directory with something odd in
  // it should still supply the libraries.
  desktop::base::Async<bool> fill(desktop::base::Executor &executor,
                                  desktop::rpc::Directory::Client &directory, std::string where);

private:
  std::string where_;
  std::vector<std::unique_ptr<MappedImage>> files_;
};

desktop::base::Async<bool> mapImage(desktop::base::Executor &executor,
                                    desktop::ChannelHandle channel, MappedImage &into) {
  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::File::kInterfaceId);
  desktop::rpc::File::Client file(transport);
  transport.start();

  auto placed = co_await file.mapRequest().send();
  transport.stop();

  if (!placed.ok()) {
    desktop::base::logError("Mapping %s failed with %ld.", into.name.c_str(),
                            static_cast<long>(placed.status()));
    desktop::base::handleClose(channel);
    co_return false;
  }

  auto window = placed.results().getOffset();
  auto size = placed.results().getSize();
  auto extent = (window + size + kPageSize - 1) & ~uint64_t{kPageSize - 1};

  try {
    // A pageset arriving over a channel says nothing about how large it is, so what it is adopted
    // as is what the window says it has to be. The whole of it is mapped rather than the file's own
    // pages, so that an offset into the pageset is an offset into this mapping too.
    into.pages = desktop::base::Pageset(
        desktop::base::PagesetRef(placed.handles.pages, static_cast<size_t>(extent)));
    into.reservation =
        desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, static_cast<size_t>(extent));

    auto at = into.reservation.map(into.pages, static_cast<size_t>(extent),
                                   desktop::MemoryPermissions::kRead,
                                   desktop::MemoryCache::kWriteBack, 0, into.reservation.start());

    into.payload.data = reinterpret_cast<const void *>(at + window);
    into.payload.offset = static_cast<size_t>(window);
    into.payload.size = static_cast<size_t>(size);
  } catch (const std::exception &thrown) {
    desktop::base::logError("Mapping %s failed: %s.", into.name.c_str(), thrown.what());
    desktop::base::handleClose(channel);
    co_return false;
  }

  desktop::base::handleClose(channel);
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
      if (co_await mapImage(executor, opened.handles.file, *mapped)) {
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

  // What holds the addresses the image is at. One for a static program, and one per object plus the
  // module table for a dynamic one. Objects opened after start-up append to it.
  std::vector<desktop::base::Vmar> image;

  // Where the program's own bytes are, for one read off a volume. Held because the graph below
  // points into this mapping of them and not into the process: a symbol table is read here to bind
  // an object opened later. Null for a program out of the archive, whose mapping is permanent.
  std::unique_ptr<MappedImage> program;

  // And where further objects come from, shared with every process built from the same install.
  // Declared before the graph so that it outlives what points into it.
  std::shared_ptr<const loader::Source> libraries;

  // And the files openObject was given a path to, which are not in that directory and so are mapped
  // one at a time. Held for the same reason `program` is -- the graph points into these mappings --
  // and declared before the graph for the same reason as well.
  std::vector<std::unique_ptr<MappedImage>> files;

  // Everything the process is made of, in initialisation order, retained for as long as it runs. An
  // object opened after start-up is placed and bound against these, so they are the difference
  // between a loader that can answer dlopen and one that cannot.
  std::vector<loader::Object> objects;

  // What openObject has handed out, by the base address of the object each open named, against the
  // number of opens outstanding. Nothing is unloaded while the process lives, so this decides what
  // closeObject will accept rather than when something goes.
  std::map<uint64_t, size_t> opened;
};

// Everything the loader holds for one program it started: the process, its memory, and the channel
// it was created holding with a server reading it.
//
// Held in a vector of pointers rather than of these, so that the address of one is stable. Two
// coroutines refer to one of these for as long as it exists -- the server's loop and the reaper --
// and a vector that grew underneath them would move what they are holding.
struct Session {
  // What names this session for as long as it exists, and is not reused. A connection to the
  // Loader's own interface outlives the session it was opened from -- both end when the process
  // does, in whichever order the two loops happen to wake -- so it holds one of these rather than a
  // pointer that erasing the session would leave dangling.
  uint64_t id = 0;

  // The program's logical name. Its own copy rather than the caller's, because what asked for it is
  // gone long before it ends and this is what says which one ended -- and because it is what a
  // later open matches against to find this instance already running.
  std::string name;

  Launched launched;

  // The loader's end of the service registry channel, and the server reading it. This is the
  // process asking the loader for things.
  //
  // The channel is declared before the server and the client below it because a member is destroyed
  // after everything declared later: a Server does not own the channel it reads, so the channel has
  // to outlive it rather than the other way round.
  desktop::base::Channel channel;

  // What that server routes to: the loader's own answers with this session attached, so that a call
  // arriving here is known to have come from this process.
  std::unique_ptr<desktop::rpc::ServiceRegistry::Service> registry;
  std::unique_ptr<desktop::rpc::ServiceRegistry::Server> server;

  // The other direction, for a program some manifest declared: the loader's end of the channel its
  // callers arrive on, and the client that says connect over it. Absent for a program that provides
  // nothing.
  desktop::base::Channel provider;
  std::unique_ptr<desktop::base::rpc::Client> transport;
  std::unique_ptr<desktop::rpc::Provider::Client> provided;

  // Set once the process has ended and everything it was running on has been given back. What is
  // left of the session at that point is the two loops, neither of which can be destroyed until it
  // has noticed its channel go.
  bool ended = false;
};

// Optional initial stream channels. Processes without redirected streams open Console.
// See services/output.md.
struct Streams {
  desktop::base::Channel standardIn;
  desktop::base::Channel standardOut;
  desktop::base::Channel standardError;

  bool any() const { return standardIn.valid() || standardOut.valid() || standardError.valid(); }
};

void buildProcess(const loader::Located &image, const loader::Source &libraries, const char *name,
                  desktop::base::Channel &serviceRegistry, desktop::base::Channel &provider,
                  desktop::base::System &system, Streams &streams,
                  const std::vector<std::string> &arguments,
                  const std::vector<std::string> &environment, Launched &launched) {
  const auto &payload = image.payload;

  desktop::base::logDebug("Loading %s: %llu bytes at offset %llu, with libraries from %s.", name,
                          static_cast<unsigned long long>(payload.size),
                          static_cast<unsigned long long>(payload.offset), libraries.describe());

  // The far ends go in as the process is made. It is the one moment a handle can be put into a
  // table that is not this process's, and everything the program is ever given afterwards arrives
  // over what goes in here.
  desktop::Handle handles[6] = {serviceRegistry.handle()};
  size_t count = 1;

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
  if (streams.standardIn.valid()) {
    standardInIndex = count;
    handles[count++] = streams.standardIn.handle();
  }

  size_t standardOutIndex = 0;
  if (streams.standardOut.valid()) {
    standardOutIndex = count;
    handles[count++] = streams.standardOut.handle();
  }

  size_t standardErrorIndex = 0;
  if (streams.standardError.valid()) {
    standardErrorIndex = count;
    handles[count++] = streams.standardError.handle();
  }

  auto created = phase("Creating the process", [&] {
    return desktop::base::Process::create(name, strlen(name), handles, count);
  });

  // Moved into the new process's table, so this one no longer names them. All or nothing, so a call
  // that raised moved neither and the caller still holds both.
  serviceRegistry.release();
  provider.release();
  system.release();

  launched.process = std::move(created.process);
  launched.space = std::move(created.space);

  // What each channel is called over there, which is a number that means nothing here. The program
  // reads them off its own initial stack.
  loader::Bootstrap bootstrap;
  bootstrap.serviceRegistry = static_cast<uint64_t>(handles[0]);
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

  loader::Layout layout{};
  if (loader::isDynamic(payload)) {
    // Everything it is made of, placed and bound before it runs. The table is what tells it what
    // those objects were, since nothing in a relocated image says so.
    //
    // Kept rather than discarded once the process is running: an object opened afterwards is bound
    // against these, and their symbol tables are readable here and nowhere else.
    auto &objects = launched.objects;
    if (!loader::resolveGraph(libraries, image, name, objects)) {
      throw desktop::InvalidFormatException();
    }

    phase("Loading the object graph",
          [&] { loader::loadGraph(launched.space, objects, launched.image, layout.entryPoint); });

    launched.image.push_back(phase("Placing the module table", [&] {
      return loader::placeModules(launched.space, objects, bootstrap.modules);
    }));
  } else {
    launched.image.push_back(phase(
        "Placing the image", [&] { return loader::placeImage(launched.space, image, layout); }));
  }

  uintptr_t stackTop = 0;
  launched.stack = phase("Building the initial stack", [&] {
    return loader::buildStack(launched.space, layout, name, arguments, environment, bootstrap,
                              stackTop);
  });

  desktop::base::logDebug(
      "%s is at %llx-%llx, entered at %llx with a stack at %llx, holding %llu, %llu and "
      "%llu.",
      name, static_cast<unsigned long long>(layout.base),
      static_cast<unsigned long long>(layout.limit),
      static_cast<unsigned long long>(layout.entryPoint), static_cast<unsigned long long>(stackTop),
      static_cast<unsigned long long>(bootstrap.serviceRegistry),
      static_cast<unsigned long long>(bootstrap.provider),
      static_cast<unsigned long long>(bootstrap.system));

  // The thread runs whether or not anything still names it, so the handle has done its work by the
  // end of this scope. The reservations have not: they are the process's memory rather than a step
  // in building it, and go when the process does.
  phase("Starting the first thread", [&] {
    auto thread =
        desktop::base::Thread::create(launched.process, reinterpret_cast<void *>(layout.entryPoint),
                                      reinterpret_cast<void *>(stackTop), nullptr);
    thread.start();
  });
}

class LoaderService;

// One program's view of the service registry.
//
// A registry channel belongs to exactly one process -- it is the end the loader kept when it made
// that process -- so this is where a call stops being anonymous. What it does is the loader's; what
// it adds is which session asked, which is what the object calls need and what nothing in the
// message itself could say.
class SessionRegistry final : public desktop::rpc::ServiceRegistry::Service {
public:
  SessionRegistry(LoaderService &loader, uint64_t session) : loader_(loader), session_(session) {}

  desktop::base::rpc::Handled open(OpenContext context) override;

private:
  LoaderService &loader_;
  const uint64_t session_;
};

// And one program's view of the Loader itself.
//
// It names its session by identifier rather than by pointer for the reason the identifier exists:
// this connection and the session it was opened from both end when the process does, and nothing
// orders the two. A call arriving after the session has been collected finds nothing, which is the
// honest answer.
class ConnectionLoader final : public desktop::rpc::Loader::Service {
public:
  ConnectionLoader(LoaderService &loader, uint64_t session) : loader_(loader), session_(session) {}

  desktop::base::rpc::Handled launch(LaunchContext context) override;
  desktop::base::rpc::Handled openObject(OpenObjectContext context) override;
  desktop::base::rpc::Handled closeObject(CloseObjectContext context) override;
  desktop::base::rpc::Handled endPrograms(EndProgramsContext context) override;

private:
  LoaderService &loader_;
  const uint64_t session_;
};

// What the loader does, both for itself and for whoever asks.
//
// It answers two interfaces. ServiceRegistry is what every process is created holding and is how
// anything reaches anything: a name goes in and a channel comes back, and the program that provides
// that name is started if it was not running. Loader is one of the services reachable that way, and
// is how a program asks for another to be started outright, or for a shared object to be placed in
// the memory of the process that asked.
//
// One object for both because they are one question. A program started because the kernel said so,
// a program started because another asked, and a program started because somebody opened a name it
// declared are all built by the same path; what differs is only who was told about it afterwards.
// The two classes above are the per-caller front to it and hold no state of their own.
class LoaderService {
public:
  LoaderService(desktop::base::Executor &executor, const Archive &archive)
      : executor_(executor), archive_(archive) {}

  // What system.boot.traceCategories asked to be traced. Applied here rather than left to the
  // environment, because the loader is started by the kernel and has no environment to read it
  // out of.
  void setTraceCategories(const std::string &requested) {
    traceRequest_ = requested;

    auto categories = desktop::base::traceParseCategories(traceRequest_.c_str());
    desktop::base::traceSetCategories(categories);

    // The kernel's mask is separate -- it has no environment to read and its records are the ones
    // no program can produce -- but it answers to the same key, because "trace scheduling" should
    // not mean asking two things in two places.
    desktop::base::traceControl(categories, nullptr);
  }

  // And what the command line asked to be logged, which is passed on and not applied: the loader's
  // own threshold was set before the first line it said, which is before there was a service here
  // to hold anything.
  void setLogSpecification(const std::string &requested) { logRequest_ = requested; }

  // What the manifests in the boot archive declare, read once before anything runs.
  //
  // A manifest that does not parse is reported and skipped rather than fatal. One bad file should
  // cost the service it describes and not the machine, and saying so at boot is what makes it
  // findable -- a service that silently did not exist would be discovered as a kNotFound much later
  // and much further away.
  void readManifests() {
    for (const auto &payload : archive_.reader.filesIn(kPackageManifestDirectory)) {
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

      // Built and said in one call rather than printed in pieces: a log line is a line, and its
      // parts have to reach the Logger together to arrive together.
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

  // The whole of what the loader does on its own initiative, in the order it has to happen.
  //
  // Mounting the system volume comes before anything else runs, because it is what decides where
  // everything else is read from. Until it is mounted the only images that exist are the ones the
  // boot archive carries, and the archive carries only what mounting a volume takes -- so a program
  // started before this has run is a program that had to be duplicated into the archive to be
  // startable at all. Afterwards there is an install, and nothing needs duplicating.
  //
  // Wrapped whole, because a Task that lets an exception out calls std::terminate, and this one
  // runs a filesystem, a driver stack and an ELF loader.
  desktop::base::Task bootstrap(std::string initialProgram,
                                std::vector<std::string> initialEnvironment) {
    try {
      // Starts Vfs, which starts the file systems, the partition layer, the device manager and the
      // drivers behind them, and ends in the handover -- connectTo adopts the installed catalog
      // before it answers for this name.
      SystemCallError status = SystemCallError::kSuccess;
      auto namespaceChannel = co_await connectTo(kNamespaceService, status);
      if (!namespaceChannel.isValid()) {
        if (status == SystemCallError::kBadFormat) {
          desktop::base::logError(
              "The system volume mounted but its /Desktop was rejected, so nothing will start. The "
              "lines above name what differs.");
        } else {
          desktop::base::logError(
              "The system volume could not be mounted (%ld), so nothing will start. The boot "
              "archive holds only what mounting it takes.",
              static_cast<long>(status));
        }

        co_return;
      }

      // Wanted for the activation it carried and not for itself, so it goes at the end of this
      // scope. The loader reaches the namespace again, through a connection of its own, whenever it
      // starts a program off the volume.
      desktop::base::Channel mounted(namespaceChannel);

      // Everything the archive could not drive. The device manager's own pass is over the drivers
      // the archive carries, because those are the only ones it could have asked for; the rest are
      // images on the volume that has just been mounted, and this is what says so.
      //
      // A warning rather than a failure: a machine that binds nothing is still a machine, and the
      // initial program should get the chance to say what it found.
      auto deviceChannel = co_await connectTo(kDeviceService, status);
      if (deviceChannel.isValid()) {
        desktop::base::Channel devices(deviceChannel);
        desktop::base::rpc::Client transport(executor_, devices.handle(),
                                             desktop::rpc::DeviceRegistry::kInterfaceId);
        desktop::rpc::DeviceRegistry::Client registry(transport);
        transport.start();

        auto rescanned = co_await registry.rescanRequest().send();
        if (!rescanned.ok()) {
          desktop::base::logWarning("The device manager would not rescan: %ld.",
                                    static_cast<long>(rescanned.status()));
        }

        transport.stop();
      } else {
        desktop::base::logWarning("There is no device manager to rescan: %ld.",
                                  static_cast<long>(status));
      }

      if (co_await startNamed(initialProgram, false, desktop::SystemRights::kNone, {}, {},
                              std::move(initialEnvironment))) {
        // The one line that says the system came up, which is why it is worth an info: everything
        // before it is the loader getting to the point of being able to start anything.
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

  // Starts a program and keeps what belongs to it.
  //
  // A service gets the channel its callers will arrive on, which is what makes it a service rather
  // than a program that happens to be running. Null rather than a raised failure, because asking
  // for a name the archive does not carry is an ordinary thing for a program to do -- and after the
  // handover it is the ordinary case, the archive carrying only what mounting a volume takes.
  //
  // The archive's copy of a program, which is where the mount itself is assembled from.
  Session *startBoot(const char *name, bool service,
                     desktop::SystemRights systemRights = desktop::SystemRights::kNone,
                     Streams streams = {}, std::vector<std::string> arguments = {},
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

    return startWith(name, service, systemRights, image, std::move(libraries), nullptr,
                     std::move(streams), std::move(arguments), std::move(environment));
  }

  // The rest of starting one, once somebody has said where its bytes are and where its libraries
  // will be found. Everything below here is the same for a program out of the archive and one off a
  // volume, which is the point of the split.
  Session *startWith(const char *name, bool service, desktop::SystemRights systemRights,
                     const loader::Located &image, std::shared_ptr<const loader::Source> libraries,
                     std::unique_ptr<MappedImage> program, Streams streams = {},
                     std::vector<std::string> arguments = {},
                     std::vector<std::string> environment = {}) {
    // Everything the loader builds inherits the request, which is what makes one setting
    // reach a service the loader started as well as a program somebody ran.
    if (!traceRequest_.empty()) {
      environment.push_back("DESKTOP_TRACE=" + traceRequest_);
    }

    if (!logRequest_.empty()) {
      environment.push_back("DESKTOP_LOG=" + logRequest_);
    }

    try {
      // Both ends before the process, because one of them has to be in hand when it is created and
      // the other is what the loader keeps in order to answer it.
      auto registry = desktop::base::Channel::create();

      // Absent for a program that provides nothing, which is two invalid handles and no channel.
      desktop::base::ChannelPair provided;
      if (service) {
        provided = desktop::base::Channel::create();
      }

      // The child may move this grant but cannot make a second live copy or attenuate one. The
      // Loader keeps the all-rights source and can prepare another grant independently.
      desktop::base::System system;
      if (systemRights != desktop::SystemRights::kNone) {
        system = desktop::base::SystemRef(desktop::base::systemHandle())
                     .duplicate(desktop::SystemRights::kTransfer | systemRights);
      }

      // Before anything is added, so that what a launch reclaims is whatever the launch before it
      // left behind. Nothing else grows these lists, so sweeping here is what bounds them -- and it
      // happens whether or not this launch succeeds, since a launch that fails is still a moment
      // when the loader was asked something.
      sweep();

      auto session = std::make_unique<Session>();
      session->id = ++lastSessionId_;
      session->name = name;

      // Before the graph is resolved, because everything in it points into one or the other: the
      // program's own mapping for the executable, and the source's for each library.
      session->launched.program = std::move(program);
      session->launched.libraries = libraries;

      desktop::base::traceBegin(kTrace, "buildProcess");
      buildProcess(image, *libraries, name, registry.second, provided.second, system, streams,
                   arguments, environment, session->launched);
      desktop::base::traceEnd(kTrace, "buildProcess");

      // Only now, because until the process is built there is a path on which the session is
      // dropped, and a channel this had already moved into it is one nothing would close.
      session->channel = std::move(registry.first);
      session->provider = std::move(provided.first);

      // The program can now ask for what it was just shown how to ask for. Started after the
      // process is, rather than before, only because there is nothing to read until there is
      // somebody to write: a channel holds what arrives either way.
      session->registry = std::make_unique<SessionRegistry>(*this, session->id);
      session->server = std::make_unique<desktop::rpc::ServiceRegistry::Server>(
          executor_, session->channel.handle(), *session->registry);
      session->server->start();

      // And the loader can now ask it for connections. The call it will make can go before the
      // program has read a byte, for the same reason.
      if (service) {
        session->transport = std::make_unique<desktop::base::rpc::Client>(
            executor_, session->provider.handle(), desktop::rpc::Provider::kInterfaceId);
        session->provided = std::make_unique<desktop::rpc::Provider::Client>(*session->transport);
        session->transport->start();
      }

      sessions_.push_back(std::move(session));

      // What gives the process's memory back when it ends. Spawned last, because it names the
      // session and the session is not in the list until here.
      auto started = sessions_.back().get();
      executor_.spawn(reap(started));
      return started;
    } catch (const std::exception &thrown) {
      desktop::base::logError("Starting %s failed: %s.", name, thrown.what());
      return nullptr;
    }
  }

  desktop::base::rpc::Handled openService(uint64_t session,
                                          desktop::rpc::ServiceRegistry::OpenContext context) {
    std::string name = context.params().getName().cStr();

    // The loader answers this one itself, so there is nobody to ask. A service registry does not
    // send a message to itself to learn what it already knows.
    if (name == kLoaderService) {
      auto pair = desktop::base::Channel::create();

      Connection connection;
      connection.channel = std::move(pair.first);
      connection.service = std::make_unique<ConnectionLoader>(*this, session);
      connection.server = std::make_unique<desktop::rpc::Loader::Server>(
          executor_, connection.channel.handle(), *connection.service);
      connection.server->start();
      local_.push_back(std::move(connection));

      // Released because the reply moves it to the caller.
      context.handles.service = pair.second.release();
      context.reply();
      co_return;
    }

    auto status = SystemCallError::kSuccess;
    auto service = co_await connectTo(name, status, session);
    if (!service.isValid()) {
      context.fail(status);
      co_return;
    }

    context.handles.service = service;
    context.reply();
    co_return;
  }

  // A channel to whichever service provides `name`, starting the program that declares it if it is
  // not already running. An invalid handle is a failure, and `status` says which.
  //
  // What ServiceRegistry::open answers with, and what the loader uses when it wants a service
  // itself -- which it does to reach the namespace. It asks itself rather than sending a message,
  // there being nobody else to ask: it is the registry. `requester` is the session that asked, or
  // zero for the loader's own opens.
  desktop::base::Async<desktop::ChannelHandle>
  connectTo(const std::string &name, SystemCallError &status, uint64_t requester = 0) {
    status = SystemCallError::kNotFound;

    auto declaration = declarationFor(name);
    if (!declaration) {
      desktop::base::logDebug("Nothing declares a service called %s.", name.c_str());
      co_return desktop::ChannelHandle();
    }

    // A successful namespace activation replaces declarations_ while this call may be suspended on
    // the provider. Keep values, not a pointer into the catalog that another handler can swap.
    auto program = declaration->program;
    auto systemRights = declaration->system;

    // Started because somebody asked for it, which is the whole point of declaring rather than
    // registering: nothing had to have run before this to make the name mean something.
    auto instance = running(program);

    // A service is not a caller of itself. What this would hand back is a channel to the server the
    // caller is running, and a reply to anything sent over it has to come from a loop that program
    // cannot run while it is waiting here. The Console reached this asking for the console: the C
    // library asks whether standard output is a terminal before flushing it, so the Console asked
    // itself as it exited and waited for an answer that could no longer come. Refused instead: a
    // program with no console writes to the log, which is where a service's output belongs.
    if (instance && requester && (instance->id == requester)) {
      desktop::base::logDebug("%s asked for %s, which it provides itself.", program.c_str(),
                              name.c_str());
      co_return desktop::ChannelHandle();
    }

    if (!instance) {
      desktop::base::logInfo("%s is not running, so opening %s starts it.", program.c_str(),
                             name.c_str());

      instance = co_await startNamed(program, true, systemRights);
      if (!instance) {
        co_return desktop::ChannelHandle();
      }
    }

    auto pair = desktop::base::Channel::create();

    // The service is told, rather than listening: it is handed this caller's end and answers when
    // it has taken it. Awaiting the reply is what makes opening mean the service accepted, rather
    // than meaning a message was written at something that may never read it.
    //
    // The wait is safe even against a process that has not started yet -- a channel holds what is
    // written to it whether or not anything is reading -- and a process that dies instead of
    // answering closes its end, which ends the reader and fails this with it.
    auto request = instance->provided->connectRequest();
    request.handles.client = pair.second.handle();

    auto response = co_await request.send();
    if (!response.ok()) {
      desktop::base::logWarning("%s would not take a caller: %ld.", program.c_str(),
                                static_cast<long>(response.status()));

      // Both ends go on the way out. The far one is gone if the call was written and still here if
      // it was not, and closing what has already gone is answered rather than fatal -- which is
      // exactly why letting the wrappers do it covers both.
      status = response.status();
      co_return desktop::ChannelHandle();
    }

    // Written, so the far end is the service's now. Released rather than left to be closed, which
    // would only be answered with kBadFile.
    pair.second.release();

    // The first accepted namespace connection is the boundary between bootstrap and the installed
    // system. The caller does not receive a usable namespace until the Loader has validated and
    // adopted the catalog mounted there; concurrent callers wait for that one decision.
    if ((name == kNamespaceService) && !co_await activateIfNeeded(*instance)) {
      status = SystemCallError::kBadFormat;
      co_return desktop::ChannelHandle();
    }

    status = SystemCallError::kSuccess;
    co_return pair.first.release();
  }

  // A program reached through the namespace. The archive stays where everything that has to exist
  // before the system volume can be mounted comes from; this is the normal path after that.
  desktop::base::Async<Session *>
  startFromNamespace(const std::string &path, bool asService = false,
                     desktop::SystemRights systemRights = desktop::SystemRights::kNone,
                     Streams streams = {}, std::vector<std::string> arguments = {},
                     std::vector<std::string> environment = {}) {
    // Where the program is, and where its libraries are. Strip the program's own name and the
    // directory holding it, and what is left is the install the two share -- so
    // /Desktop/Apps/Hello has its libraries in /Desktop/Libraries, which is the layout the archive
    // uses as well.
    auto lastSlash = path.rfind('/');
    if (!lastSlash || (lastSlash == std::string::npos)) {
      desktop::base::logWarning("%s does not name a program inside a directory.", path.c_str());
      co_return nullptr;
    }

    auto name = path.substr(lastSlash + 1);
    auto directory = path.substr(0, lastSlash);
    auto install = directory.rfind('/');
    if (install == std::string::npos) {
      desktop::base::logWarning("%s does not name a program inside an install.", path.c_str());
      co_return nullptr;
    }

    auto librariesPath = directory.substr(0, install) + '/' + std::string(kLibrariesName);

    DESKTOP_TRACE_SCOPE(kTrace, "startFromNamespace");

    desktop::base::traceBegin(kTrace, "reachNamespace");
    auto status = SystemCallError::kSuccess;
    auto service = co_await connectTo(kNamespaceService, status);
    if (!service.isValid()) {
      desktop::base::logError("The loader could not reach the namespace: %ld.",
                              static_cast<long>(status));
      co_return nullptr;
    }

    desktop::base::rpc::Client namespaceTransport(executor_, service,
                                                  desktop::rpc::Vfs::kInterfaceId);
    desktop::rpc::Vfs::Client namespaces(namespaceTransport);
    namespaceTransport.start();

    auto rooted = co_await namespaces.rootRequest().send();
    desktop::base::traceEnd(kTrace, "reachNamespace");
    if (!rooted.ok()) {
      desktop::base::logError("The namespace would not answer with a root: %ld.",
                              static_cast<long>(rooted.status()));
      co_return nullptr;
    }

    desktop::base::rpc::Client rootTransport(executor_, rooted.handles.root,
                                             desktop::rpc::Directory::kInterfaceId);
    desktop::rpc::Directory::Client root(rootTransport);
    rootTransport.start();

    desktop::base::traceBegin(kTrace, "walkToProgram");
    auto opened = co_await desktop::vfs::openPath(executor_, root, path);
    desktop::base::traceEnd(kTrace, "walkToProgram");
    if (!opened.ok() || !opened.file.isValid()) {
      desktop::base::logDebug("Walking to %s said %ld.", path.c_str(),
                              static_cast<long>(opened.status));
      co_return nullptr;
    }

    auto program = std::make_unique<MappedImage>();
    program->name = name;
    desktop::base::traceBegin(kTrace, "mapProgram");
    auto mapped = co_await mapImage(executor_, opened.file, *program);
    desktop::base::traceEnd(kTrace, "mapProgram");
    if (!mapped) {
      co_return nullptr;
    }

    auto libraries = co_await librariesAt(root, librariesPath);
    if (!libraries) {
      co_return nullptr;
    }

    loader::Located image{program->payload, program->pages};
    desktop::base::traceBegin(kTrace, "startWith");
    auto *session = startWith(name.c_str(), asService, systemRights, image, std::move(libraries),
                              std::move(program), std::move(streams), std::move(arguments),
                              std::move(environment));
    desktop::base::traceEnd(kTrace, "startWith");

    rootTransport.stop();
    namespaceTransport.stop();
    desktop::base::handleClose(rooted.handles.root);
    desktop::base::handleClose(service);
    co_return session;
  }

  desktop::base::rpc::Handled launch(desktop::rpc::Loader::LaunchContext context) {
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

    // What the caller chose for it to print to, which is usually nothing at all: a process given no
    // stream opens the console itself. Claimed here so that every way out of this closes them --
    // they arrived in this process's table when the message did, and a launch that fails must not
    // leave a channel nobody holds.
    Streams streams;
    streams.standardIn =
        desktop::base::Channel(desktop::base::ChannelRef(context.paramHandles.standardIn));
    streams.standardOut =
        desktop::base::Channel(desktop::base::ChannelRef(context.paramHandles.standardOut));
    streams.standardError =
        desktop::base::Channel(desktop::base::ChannelRef(context.paramHandles.standardError));

    // Once the installed catalog is active, a bare name is resolved inside it too. An absolute path
    // remains useful for launching an image outside the catalog's Apps directory.
    auto *session =
        requested.starts_with('/')
            ? co_await startFromNamespace(requested, false, desktop::SystemRights::kNone,
                                          std::move(streams), std::move(arguments),
                                          std::move(environment))
            : co_await startNamed(requested, false, desktop::SystemRights::kNone,
                                  std::move(streams), std::move(arguments), std::move(environment));
    if (!session) {
      // Nothing distinguishes an archive with no such entry from an image that would not load, at
      // this level: both are the name not naming something startable.
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    // A duplicate, because sending a handle moves it: replying with the one held here would answer
    // the caller and leave the loader unable to name what it had just built. The caller gets every
    // right, which is what it needs to wait for the process and read the code it ended with.
    try {
      auto copy = session->launched.process.duplicate(desktop::ProcessRights::kAll);
      context.handles.process = copy.release();
    } catch (const std::exception &thrown) {
      context.fail(desktop::base::errorOf(thrown));
      co_return;
    }

    context.reply();
    co_return;
  }

  // Ends every program of one kind, so that a machine can stop with nothing still writing.
  //
  // Only the Loader holds a process handle, which is why this is here rather than in the service
  // that decides a machine should stop. See services/power.md for the ordering this is a step of.
  desktop::base::rpc::Handled endPrograms(uint64_t sessionId,
                                          desktop::rpc::Loader::EndProgramsContext context) {
    // Who is asking, settled from the session the connection was opened from rather than from
    // anything in the message. The Loader minted that session when it created the process, so it
    // cannot be forged; a program launched under the name `Power` provides nothing and is refused
    // by the first half of this.
    auto *caller = sessionById(sessionId);
    const auto *power = declarationFor("power");
    if (!caller || caller->ended || !caller->provided || !power ||
        (caller->name != power->program)) {
      desktop::base::logWarning("%s asked to end programs and is not the power service.",
                                caller ? caller->name.c_str() : "A collected session");
      context.fail(SystemCallError::kAccess);
      co_return;
    }

    auto services = context.params().getScope() == ::ProgramScope::SERVICES;
    auto grace = context.params().getGraceMilliseconds();

    std::vector<std::string> keep;
    for (auto name : context.params().getKeep()) {
      keep.emplace_back(name.cStr());
    }

    // Identifiers rather than pointers, because everything below suspends and a session can be
    // collected while this waits. Each one is looked up again on every use.
    std::vector<uint64_t> targets;
    for (const auto &session : sessions_) {
      if (session->ended || (session->id == sessionId) ||
          (static_cast<bool>(session->provided) != services)) {
        continue;
      }

      if (std::find(keep.begin(), keep.end(), session->name) != keep.end()) {
        continue;
      }

      targets.push_back(session->id);
    }

    auto timer = desktop::base::Timer::create();

    // Polled rather than waited on. Each of these already has a reaper parked on its process
    // handle, and that reaper is what sets `ended` and gives the memory back; a second waiter on
    // the same handle would race it to a session it is about to mark. The slice is short enough
    // that a program which exits promptly is not held up by it.
    auto settle = [&](uint64_t milliseconds) -> desktop::base::Async<bool> {
      constexpr uint64_t kSlice = 25;
      for (uint64_t waited = 0; waited < milliseconds; waited += kSlice) {
        auto outstanding = false;
        for (auto id : targets) {
          const auto *session = sessionById(id);
          outstanding = outstanding || (session && !session->ended);
        }

        if (!outstanding) {
          break;
        }

        timer.set(desktop::kSystemCallTimerRelative, kSlice * 1000, kSlice * 1000 / 2);
        co_await desktop::base::Awaitable(executor_, timer.handle());
      }

      co_return true;
    };

    (void)co_await settle(grace);

    uint32_t terminated = 0;
    for (auto id : targets) {
      auto *session = sessionById(id);
      if (!session || session->ended || !session->launched.process.valid()) {
        continue;
      }

      desktop::base::logInfo("%s did not stop when asked, and is being ended.",
                             session->name.c_str());
      session->launched.process.terminate(0);
      ++terminated;
    }

    // Terminating does not wait, and what makes the memory the machine's again is the reaper
    // noticing. A caller about to flush volumes wants that to have happened.
    if (terminated) {
      (void)co_await settle(kTerminationSettleMilliseconds);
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
    desktop::base::logInfo("%u %s ended, %u of them by force, and %u would not.", counted,
                           services ? "service(s)" : "app(s)", terminated, remaining);
    context.reply();
    co_return;
  }

  // Places a shared object in the memory of the process that asked, and everything that object
  // needs along with it.
  //
  // The same placement and binding a launch does, against a graph the loader kept rather than one
  // it has just built. Which process it goes into is not in the message: it is the session the
  // connection was opened from, and there is no way to name another.
  //
  // Nothing here calls into the process. The initialisers of what was placed are named in the reply
  // and run by the caller, because a constructor runs on the caller's stack in the caller's address
  // space and the loader has neither.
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

    // A statically linked program is made of itself: there is no graph to add to and no relocation
    // in it that could reach what was added.
    if (launched.objects.empty() || !launched.libraries) {
      desktop::base::logDebug("%s is not made of objects, so %s cannot be opened in it.",
                              session->name.c_str(), name.c_str());
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    // A name with a slash in it is a path, as it is wherever dlopen is: the object is whatever file
    // is at that path rather than whatever the install's library directory calls it. Everything
    // beneath it is still a soname and still comes from that directory -- see PathSource.
    //
    // A name is an identity here, so the same file opened once by path and once by soname is two
    // objects and is placed twice. Nothing compares files, there being no identity to compare in
    // what a Source hands back.
    std::unique_ptr<MappedImage> file;
    auto byPath = name.find('/') != std::string::npos;
    for (const auto &object : launched.objects) {
      byPath = byPath && (object.name != name);
    }

    if (byPath) {
      file = co_await mapFileAt(name);
      if (!file) {
        desktop::base::logWarning("%s asked for %s, which is not a file it can open.",
                                  session->name.c_str(), name.c_str());
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    }

    // The session may have ended while that walk was outstanding, which would have left `launched`
    // naming nothing.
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

    // What to go back to if this does not finish. Everything appended below describes memory that
    // was never mapped, and leaving it in the graph would let a later open bind against an object
    // that is not there.
    auto before = launched.objects.size();

    size_t added = 0;
    size_t root = 0;
    if (!loader::extendGraph(source, name, global, launched.objects, added, root)) {
      launched.objects.resize(before);
      desktop::base::logWarning("%s asked for %s, which could not be resolved.",
                                session->name.c_str(), name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    try {
      loader::loadAdded(launched.space, launched.objects, added, launched.image);
    } catch (const std::exception &thrown) {
      launched.objects.resize(before);
      desktop::base::logWarning("%s asked for %s, which would not load: %s.", session->name.c_str(),
                                name.c_str(), thrown.what());
      context.fail(desktop::base::errorOf(thrown));
      co_return;
    }

    // Now that the graph holds it. What was just placed reads its symbol tables out of this mapping
    // for as long as the process runs, the same way the program's own does.
    if (file) {
      launched.files.push_back(std::move(file));
    }

    auto base = launched.objects[root].base;

    // Counted before the reply, because the reply is what the caller turns into a handle: an open
    // that was answered and not counted is one no close could ever balance.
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
      entry.setPhdrCount(object.phdrCount);
      entry.setInitArray(object.initArray ? object.base + object.initArray : 0);
      entry.setInitCount(object.initCount);
    }

    desktop::base::logDebug("%s opened %s at %llx, placing %u object(s).", session->name.c_str(),
                            name.c_str(), static_cast<unsigned long long>(base), placed.size());

    context.reply();
    co_return;
  }

  // Gives back one reference. The object stays where it is; see loader.capnp.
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
  // The name the loader answers itself. Not declared by a manifest, because the program providing
  // it is this one and it is already running.
  static constexpr const char *kLoaderService = "loader";

  // A package manifest is a file in the manifest directory whose name ends this way. By suffix
  // rather than by a list somewhere, so that adding a service is adding a file.
  static bool isManifest(std::string_view name) {
    return name.size() > 5 && name.substr(name.size() - 5) == ".json";
  }

  enum class CatalogState { kBootstrap, kActivating, kInstalled, kRejected };

  // Maps one file reached from the namespace root. mapImage consumes the file handle on both
  // success and failure.
  desktop::base::Async<bool> mapPath(desktop::rpc::Directory::Client &root, std::string_view path,
                                     MappedImage &image) {
    auto opened = co_await desktop::vfs::openPath(executor_, root, path);
    if (!opened.ok() || !opened.file.isValid()) {
      desktop::base::logDebug("Walking to %.*s said %ld.", static_cast<int>(path.size()),
                              path.data(), static_cast<long>(opened.status));
      co_return false;
    }

    image.name = path;
    co_return co_await mapImage(executor_, opened.file, image);
  }

  // One file of the namespace, mapped where this process can read it. Null for a path nothing is at
  // or a file that will not map.
  //
  // What openObject uses for a name that is a path. startFromNamespace does the same walk inline
  // rather than calling this, because it wants the install's library directory out of the same root
  // and reaching the namespace twice would put a round trip in every launch.
  desktop::base::Async<std::unique_ptr<MappedImage>> mapFileAt(const std::string &path) {
    auto status = SystemCallError::kSuccess;
    auto service = co_await connectTo(kNamespaceService, status);
    if (!service.isValid()) {
      desktop::base::logError("The loader could not reach the namespace: %ld.",
                              static_cast<long>(status));
      co_return nullptr;
    }

    desktop::base::rpc::Client namespaceTransport(executor_, service,
                                                  desktop::rpc::Vfs::kInterfaceId);
    desktop::rpc::Vfs::Client namespaces(namespaceTransport);
    namespaceTransport.start();

    auto rooted = co_await namespaces.rootRequest().send();
    if (!rooted.ok()) {
      desktop::base::logError("The namespace would not answer with a root: %ld.",
                              static_cast<long>(rooted.status()));
      namespaceTransport.stop();
      desktop::base::handleClose(service);
      co_return nullptr;
    }

    desktop::base::rpc::Client rootTransport(executor_, rooted.handles.root,
                                             desktop::rpc::Directory::kInterfaceId);
    desktop::rpc::Directory::Client root(rootTransport);
    rootTransport.start();

    std::unique_ptr<MappedImage> file;
    auto opened = co_await desktop::vfs::openPath(executor_, root, path);
    if (!opened.ok() || !opened.file.isValid()) {
      desktop::base::logDebug("Walking to %s said %ld.", path.c_str(),
                              static_cast<long>(opened.status));
    } else {
      file = std::make_unique<MappedImage>();
      file->name = path;
      if (!co_await mapImage(executor_, opened.file, *file)) {
        file.reset();
      }
    }

    rootTransport.stop();
    namespaceTransport.stop();
    desktop::base::handleClose(rooted.handles.root);
    desktop::base::handleClose(service);
    co_return file;
  }

  // The library directory at `path`, mapped once and shared by every process built from it.
  //
  // Held rather than rebuilt per launch for two reasons. A process keeps its object graph for as
  // long as it runs, and that graph reads symbol tables out of these mappings, so the source has to
  // outlive the launch that used it. And walking a directory and mapping every file in it is the
  // slowest part of starting a program off the volume, which the second launch out of an install
  // now skips entirely.
  //
  // Safe to hold because /Desktop is mounted read-only and sealed -- see services/storage.md -- so
  // there is no moment at which one of these files becomes something else.
  desktop::base::Async<std::shared_ptr<const loader::Source>>
  librariesAt(desktop::rpc::Directory::Client &root, const std::string &path) {
    if (auto found = librarySources_.find(path); found != librarySources_.end()) {
      co_return found->second;
    }

    desktop::base::traceBegin(kTrace, "walkToLibraries");
    auto opened = co_await desktop::vfs::openPath(executor_, root, path);
    desktop::base::traceEnd(kTrace, "walkToLibraries");
    if (!opened.ok() || !opened.directory.isValid()) {
      desktop::base::logDebug("Walking to %s said %ld.", path.c_str(),
                              static_cast<long>(opened.status));
      co_return nullptr;
    }

    desktop::base::rpc::Client transport(executor_, opened.directory,
                                         desktop::rpc::Directory::kInterfaceId);
    desktop::rpc::Directory::Client directory(transport);
    transport.start();

    auto source = std::make_shared<NamespaceSource>();
    desktop::base::traceBegin(kTrace, "fillLibraries");
    auto filled = co_await source->fill(executor_, directory, path);
    desktop::base::traceEnd(kTrace, "fillLibraries");
    transport.stop();
    desktop::base::handleClose(opened.directory);

    if (!filled) {
      co_return nullptr;
    }

    // Asked again, because filling one suspends and another launch may have finished the same walk
    // in the meantime. Whichever arrived first is the one everything uses; this one's mapping goes
    // as the pointer does.
    co_return librarySources_.emplace(path, std::move(source)).first->second;
  }

  // Lists the files directly in one installed directory. Subdirectories do not name programs or
  // package manifests and are ignored, just as the archive's filesIn() ignores deeper descendants.
  desktop::base::Async<bool> listFiles(desktop::rpc::Directory::Client &root, std::string_view path,
                                       std::vector<std::string> &files) {
    auto opened = co_await desktop::vfs::openPath(executor_, root, path);
    if (!opened.ok() || !opened.directory.isValid()) {
      desktop::base::logDebug("Walking to %.*s said %ld.", static_cast<int>(path.size()),
                              path.data(), static_cast<long>(opened.status));
      co_return false;
    }

    desktop::base::Channel directoryChannel(opened.directory);
    desktop::base::rpc::Client transport(executor_, directoryChannel.handle(),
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
  // swap at the end is a one-way trust boundary: a partially installed catalog must leave the
  // complete bootstrap catalog in place, never become a hybrid of the two.
  desktop::base::Async<bool> readInstalledCatalog(desktop::rpc::Directory::Client &root,
                                                  std::vector<loader::Declaration> &installed) {
    // The configuration on disk must be the configuration that selected this disk. Exact equality
    // also catches a stale install whose stable identifier happened to be reused.
    desktop::BootArchive::File bootConfiguration;
    if (!archive_.reader.find(kBootConfiguration, bootConfiguration)) {
      desktop::base::logWarning("The boot archive has no %.*s.",
                                static_cast<int>(kBootConfiguration.size()),
                                kBootConfiguration.data());
      co_return false;
    }

    MappedImage diskConfiguration;
    if (!co_await mapPath(root, kBootConfiguration, diskConfiguration)) {
      co_return false;
    }
    if ((diskConfiguration.payload.size != bootConfiguration.size) ||
        memcmp(diskConfiguration.payload.data, bootConfiguration.data, bootConfiguration.size)) {
      desktop::base::logWarning(
          "The installed boot configuration does not match the one that selected it.");
      co_return false;
    }

    // Both are required parts of an install even though adopting the service catalog does not read
    // their contents yet. A later launch must not be the first time their absence is discovered.
    std::vector<std::string> applicationFiles;
    std::vector<std::string> libraryFiles;
    if (!co_await listFiles(root, kAppsDirectory, applicationFiles) ||
        !co_await listFiles(root, kLibrariesDirectory, libraryFiles)) {
      co_return false;
    }

    std::vector<std::string> manifestFiles;
    if (!co_await listFiles(root, kPackageManifestDirectory, manifestFiles)) {
      co_return false;
    }

    for (const auto &name : manifestFiles) {
      if (!isManifest(name)) {
        continue;
      }

      auto path = std::string(kPackageManifestDirectory) + '/' + name;
      MappedImage manifest;
      if (!co_await mapPath(root, path, manifest)) {
        co_return false;
      }

      loader::Declaration declaration;
      std::string error;
      auto text =
          std::string_view(static_cast<const char *>(manifest.payload.data), manifest.payload.size);
      if (!loader::parseManifest(text, declaration, error)) {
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

      desktop::base::logDebug("%s declares %s providing%s.", path.c_str(), program.c_str(),
                              provided.c_str());
    }

    std::vector<std::string> serviceFiles;
    if (!co_await listFiles(root, kServicesDirectory, serviceFiles)) {
      co_return false;
    }

    for (const auto &declaration : installed) {
      if (std::find(serviceFiles.begin(), serviceFiles.end(), declaration.program) ==
          serviceFiles.end()) {
        desktop::base::logWarning(
            "The installed catalog declares %s, but /Desktop/Services does not hold it.",
            declaration.program.c_str());
        co_return false;
      }
    }

    // Anything trusted during bootstrap must mean exactly the same thing in the installed catalog.
    // Running instances are retained, so accepting changed authority here would make their manifest
    // depend on whether they happened to start before or after the handoff.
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

  // Opens a private connection to the already-running VFS and adopts a complete installed catalog.
  // The connection being opened for the original caller is kept separate, so none of the messages
  // used to validate the install can be observed or influenced by that caller.
  desktop::base::Async<bool> activateSystem(Session &instance) {
    auto pair = desktop::base::Channel::create();
    auto request = instance.provided->connectRequest();
    request.handles.client = pair.second.handle();

    auto connected = co_await request.send();
    if (!connected.ok()) {
      desktop::base::logError("Vfs would not take the Loader's catalog connection: %ld.",
                              static_cast<long>(connected.status()));
      co_return false;
    }
    pair.second.release();

    desktop::base::rpc::Client namespaceTransport(executor_, pair.first.handle(),
                                                  desktop::rpc::Vfs::kInterfaceId);
    desktop::rpc::Vfs::Client namespaces(namespaceTransport);
    namespaceTransport.start();

    auto rooted = co_await namespaces.rootRequest().send();
    if (!rooted.ok()) {
      desktop::base::logError("The namespace would not answer the Loader with a root: %ld.",
                              static_cast<long>(rooted.status()));
      namespaceTransport.stop();
      co_return false;
    }

    desktop::base::Channel rootChannel(rooted.handles.root);
    desktop::base::rpc::Client rootTransport(executor_, rootChannel.handle(),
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

  // Coalesces every VFS open onto one activation. Closing the held ends wakes waiters whether the
  // result was success or failure; the state they observe says which.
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

  // A bare program or service name comes from the private archive until activation and the system
  // install afterwards. The state changes only after the installed view has been validated in full.
  desktop::base::Async<Session *>
  startNamed(const std::string &name, bool service,
             desktop::SystemRights systemRights = desktop::SystemRights::kNone,
             Streams streams = {}, std::vector<std::string> arguments = {},
             std::vector<std::string> environment = {}) {
    if (catalogState_ == CatalogState::kInstalled) {
      auto directory = service ? kServicesDirectory : kAppsDirectory;
      auto path = std::string(directory) + '/' + name;
      co_return co_await startFromNamespace(path, service, systemRights, std::move(streams),
                                            std::move(arguments), std::move(environment));
    }

    co_return startBoot(name.c_str(), service, systemRights, std::move(streams),
                        std::move(arguments), std::move(environment));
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

  // The session an identifier names, or null for one that has been collected. See Session::id.
  Session *sessionById(uint64_t id) {
    for (const auto &session : sessions_) {
      if (session->id == id) {
        return session.get();
      }
    }

    return nullptr;
  }

  // The running service instance of a program, or null. A scan of a handful, which is cheaper than
  // the map that would avoid it -- and it answers from the sessions themselves rather than from a
  // pointer kept beside the declaration, so there is no second place for a collected session to be
  // remembered in.
  //
  // Only a session started as a service has a provider to open connections on. `Console` is both a
  // declared service and an application, and an instance somebody launched is not the one a
  // manifest declared: matching it would be matching a session there is nothing to ask.
  Session *running(const std::string &program) {
    for (const auto &session : sessions_) {
      if (!session->ended && session->provided && (session->name == program)) {
        return session.get();
      }
    }

    return nullptr;
  }

  // Waits for one program to end and gives back everything it was running on.
  //
  // A coroutine on the same executor the service runs on, so the loader is answering calls the
  // whole time it is waiting -- which it has to be, since the programs it is waiting for are the
  // ones asking. A process becomes signalled once, so this wakes once and is done.
  desktop::base::Task reap(Session *session) {
    auto status = co_await desktop::base::Awaitable(executor_, session->launched.process.handle());

    long code = -1;
    if (status != SystemCallError::kSuccess) {
      desktop::base::logError("Waiting for %s failed with %ld.", session->name.c_str(),
                              static_cast<long>(status));
    } else {
      // Caught rather than allowed out. This is a detached task, whose promise sends an escaped
      // exception to std::terminate, so nothing in here may raise past this point.
      try {
        code = session->launched.process.exitCode();
      } catch (const std::exception &thrown) {
        desktop::base::logError("Reading the exit code of %s failed: %s.", session->name.c_str(),
                                thrown.what());
      }
    }

    desktop::base::logDebug("%s exited with code %ld.", session->name.c_str(), code);

    // The memory, which is the part worth reclaiming: the reservations are the process's address
    // space, and the last handle naming one is what releases every page in it. Safe now and not one
    // moment sooner -- the process they belonged to has ended.
    //
    // Replaced rather than closed one at a time, so that what gives it all back is the destructors
    // and nothing here can raise.
    session->launched = Launched();

    // Neither loop is touched. Each holds a reference to the object driving it and is still
    // suspended on a channel whose far end has just gone with the process; the read that notices
    // has not happened yet, and destroying either before it does leaves a coroutine to wake into
    // freed memory. sweep() collects them once they have.
    //
    // Marked first, because it is what stops the next open from handing a caller to a process that
    // has ended.
    session->ended = true;
  }

  // What has finished being used. Two conditions on a session, because a process ending and the
  // loops that were reading it noticing are different moments, and only the second makes them safe
  // to destroy.
  void sweep() {
    std::erase_if(local_,
                  [](const Connection &connection) { return connection.server->finished(); });

    std::erase_if(sessions_, [](const std::unique_ptr<Session> &session) {
      if (!session->ended || !session->server->finished()) {
        return false;
      }

      if (session->transport && !session->transport->finished()) {
        return false;
      }

      // The ends of the channels go with the session, which is what erasing it is. Nothing has read
      // either since their far ends closed.
      desktop::base::logDebug("Collected the session of %s.", session->name.c_str());
      return true;
    });
  }

  // One connection to the loader's own Loader interface. The channel is here beside the server
  // because a Server does not own the channel it reads, and is declared first so that it is
  // destroyed after it. The service the server routes to is between them for the same reason.
  struct Connection {
    desktop::base::Channel channel;
    std::unique_ptr<ConnectionLoader> service;
    std::unique_ptr<desktop::rpc::Loader::Server> server;
  };

  desktop::base::Executor &executor_;
  const Archive &archive_;
  std::vector<loader::Declaration> declarations_;
  std::vector<std::unique_ptr<Session>> sessions_;

  // Never reused, so that a connection holding one names either the session it was opened from or
  // nothing at all.
  uint64_t lastSessionId_ = 0;

  // By the path they were walked from. See librariesAt.
  std::map<std::string, std::shared_ptr<const loader::Source>> librarySources_;
  CatalogState catalogState_ = CatalogState::kBootstrap;
  std::vector<desktop::base::Channel> activationWaiters_;

  // Empty when nothing is being traced, which is the ordinary case and costs a launch one test.
  std::string traceRequest_;

  // And empty when the command line asked for no particular level, which is the ordinary case: what
  // is kept is then the system.log settings' business.
  std::string logRequest_;

  // Connections to the loader's own Loader interface, which belong to nobody else and so are kept
  // here. Collected when their loops end, which is when the process that opened them went.
  std::vector<Connection> local_;
};

// Out of line because each of these is the loader's answer with a session attached, and the loader
// is what they are attached to. None of them is a coroutine: what they hand the context to is.
desktop::base::rpc::Handled SessionRegistry::open(OpenContext context) {
  return loader_.openService(session_, std::move(context));
}

desktop::base::rpc::Handled ConnectionLoader::launch(LaunchContext context) {
  return loader_.launch(std::move(context));
}

desktop::base::rpc::Handled ConnectionLoader::openObject(OpenObjectContext context) {
  return loader_.openObject(session_, std::move(context));
}

desktop::base::rpc::Handled ConnectionLoader::closeObject(CloseObjectContext context) {
  return loader_.closeObject(session_, std::move(context));
}

desktop::base::rpc::Handled ConnectionLoader::endPrograms(EndProgramsContext context) {
  return loader_.endPrograms(session_, std::move(context));
}
} // namespace

int main(int, char *argv[], char *[]) {
  // Before the first line this program says, so that a run asking for more of them gets the ones
  // the archive is mapped by as well as the rest.
  auto request = parseCommandLine(commandLine());
  if (request.log) {
    desktop::base::setLogThreshold(request.log->c_str());
  }

  Archive archive;

  // The one place the loader has nothing to fall back on: without the archive there is nothing to
  // start and nobody to tell.
  try {
    archive = mapArchive();
  } catch (const std::exception &thrown) {
    desktop::base::logWarning("There is no boot archive to load anything out of: %s.",
                              thrown.what());
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("The loader has no port to run on.");
    return 1;
  }

  LoaderService service(executor, archive);
  service.readManifests();

  BootConfiguration configuration;
  if (!readBootConfiguration(archive, configuration)) {
    return 1;
  }

  // Before anything else is started, so that the loader's own spans cover the first launch as well
  // as the rest.
  //
  // The command line wins over the setting, which is the whole point of there being a line: the
  // setting is what this install boots with and the line is what somebody asked for this once. An
  // empty value is an answer rather than an absence -- `trace=` on the line turns off an install
  // that traces.
  service.setTraceCategories(request.trace.value_or(configuration.traceCategories));
  service.setLogSpecification(request.log.value_or(std::string()));

  executor.spawn(service.bootstrap(std::move(configuration.initialProgram),
                                   std::move(configuration.environment)));

  // And never comes back. The loader outlives everything it starts, because the whole of what it is
  // for is to be there when something asks -- there is no moment at which the last program has run
  // and no program can arrive afterwards.
  //
  // Which is why each session reclaims itself rather than being cleaned up on the way out: nothing
  // here is on a path that ends. A process that exits has its memory given back by the coroutine
  // watching it, and what is left of its session goes at the next launch.
  //
  // Nothing calls stop(), so this returns only if the loop breaks for a reason of its own.
  executor.run();

  desktop::base::logError("The loader's loop ended, which it should not have.");
  return 1;
}
