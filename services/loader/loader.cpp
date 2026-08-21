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

#include <base/channel.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system.h>
#include <base/thread.h>
#include <base/vmar.h>
#include <desktop/types.h>
#include <exception>
#include <loader.rpc.h>
#include <memory>
#include <service_registry.rpc.h>
#include <stdio.h>
#include <string.h>
#include <string_view>
#include <utility>
#include <vector>

// The first user mode program. The kernel starts this one, having copied it into a fresh address
// space itself, and it starts everything else: given a name in the boot archive it makes a process,
// places the image's segments in that process's memory, builds the stack the C library expects and
// lets the first thread go.
//
// The kernel is not involved in any of that. kernel/process/loader.cpp knows how to start exactly
// one static image and is meant to stay that way; everything here is ordinary system calls made
// against handles to somebody else's process.
//
// Starting a program is also what this offers to programs it has started, over the channel each of
// them is created holding. That is the whole of the arrangement: a process can ask for another one
// because it was given a way to ask, and a process given nothing can ask for nothing.
namespace {

using desktop::SystemCallError;

// What the loader starts. One name for now, and the archive says where the bytes are.
constexpr char kProgram[] = "Test";
constexpr std::string_view kAppsDirectory = "/Desktop/Apps";
constexpr std::string_view kServicesDirectory = "/Desktop/Services";
constexpr std::string_view kPackageManifestDirectory = "/Desktop/Manifests/Packages";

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
    printf("%s failed: %s.\n", name, thrown.what());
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
    printf("Cannot read the boot archive: %s.\n",
           desktop::bootArchiveStatusMessage(archive.reader.status()));
    throw desktop::InvalidFormatException();
  }

  printf("The boot archive is %llu bytes, mapped at %p.\n", static_cast<unsigned long long>(extent),
         archive.base);

  return archive;
}

// A process the loader started, and everything the loader has to go on holding for it.
//
// The reservations are the point. A reservation lives exactly as long as a handle names it, and the
// mappings placed in one are part of it, so these are not leftovers from building the process --
// they are what its memory is. Closing them is what taking a process apart means, and doing it
// while the process still runs takes the ground out from under it.
//
// The address space handle goes with them, and is what a later phase reaches for when it wants to
// place something else in a process that is already running.
struct Launched {
  desktop::base::Process process;
  desktop::base::AddressSpace space;
  desktop::base::Vmar stack;

  // What holds the addresses the image is at. One for a static program, and one per object plus the
  // module table for a dynamic one.
  std::vector<desktop::base::Vmar> image;
};

// Everything the loader holds for one program it started: the process, its memory, and the channel
// it was created holding with a server reading it.
//
// Held in a vector of pointers rather than of these, so that the address of one is stable. Two
// coroutines refer to one of these for as long as it exists -- the server's loop and the reaper --
// and a vector that grew underneath them would move what they are holding.
struct Session {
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

// Builds a process out of an image and starts it. The handles it is built holding are the caller's
// to have prepared: the service registry every process gets, and for a service the channel its
// callers will arrive on, and an optional narrowed System handle. They are taken by reference
// because processCreate moves what it is given, which is a thing the caller has to be told about.
//
// Raises on anything that stops the process being built, and leaves what it had got as far as in
// `launched` -- which the caller drops, and dropping is what gives it back.
void buildProcess(const Archive &archive, std::string_view directory, const char *name,
                  desktop::base::Channel &serviceRegistry, desktop::base::Channel &provider,
                  desktop::base::System &system, Launched &launched) {
  loader::Payload payload{};
  if (!archive.reader.findIn(directory, name, payload)) {
    printf("The boot archive has no %s in %.*s.\n", name, static_cast<int>(directory.size()),
           directory.data());
    throw desktop::NotFoundException();
  }

  printf("Loading %s: %llu bytes at offset %llu in the archive.\n", name,
         static_cast<unsigned long long>(payload.size),
         static_cast<unsigned long long>(payload.offset));

  // The far ends go in as the process is made. It is the one moment a handle can be put into a
  // table that is not this process's, and everything the program is ever given afterwards arrives
  // over what goes in here.
  desktop::Handle handles[3] = {serviceRegistry.handle()};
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

  loader::Layout layout{};
  if (loader::isDynamic(payload)) {
    // Everything it is made of, placed and bound before it runs. The table is what tells it what
    // those objects were, since nothing in a relocated image says so.
    std::vector<loader::Object> objects;
    if (!loader::resolveGraph(archive.reader, payload, name, objects)) {
      throw desktop::InvalidFormatException();
    }

    phase("Loading the object graph", [&] {
      loader::loadGraph(launched.space, archive.pageset, objects, launched.image,
                        layout.entryPoint);
    });

    launched.image.push_back(phase("Placing the module table", [&] {
      return loader::placeModules(launched.space, objects, bootstrap.modules);
    }));
  } else {
    launched.image.push_back(phase("Placing the image", [&] {
      return loader::placeImage(launched.space, archive.pageset, payload, layout);
    }));
  }

  uintptr_t stackTop = 0;
  launched.stack = phase("Building the initial stack", [&] {
    return loader::buildStack(launched.space, layout, name, bootstrap, stackTop);
  });

  printf("%s is at %llx-%llx, entered at %llx with a stack at %llx, holding %llu, %llu and "
         "%llu.\n",
         name, static_cast<unsigned long long>(layout.base),
         static_cast<unsigned long long>(layout.limit),
         static_cast<unsigned long long>(layout.entryPoint),
         static_cast<unsigned long long>(stackTop),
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

// What the loader does, both for itself and for whoever asks.
//
// It answers two interfaces. ServiceRegistry is what every process is created holding and is how
// anything reaches anything: a name goes in and a channel comes back, and the program that provides
// that name is started if it was not running. Loader is one of the services reachable that way, and
// is how a program asks for another to be started outright.
//
// One object for both because they are one question. A program started because the kernel said so,
// a program started because another asked, and a program started because somebody opened a name it
// declared are all built by the same path; what differs is only who was told about it afterwards.
class LoaderService : public desktop::rpc::Loader::Service,
                      public desktop::rpc::ServiceRegistry::Service {
public:
  LoaderService(desktop::base::Executor &executor, const Archive &archive)
      : executor_(executor), archive_(archive) {}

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
      if (!loader::parseManifest(static_cast<const char *>(payload.data), declaration, error)) {
        printf("%.*s is not a manifest: %s.\n", static_cast<int>(payload.path.size()),
               payload.path.data(), error.c_str());
        continue;
      }

      auto program = declaration.program;
      auto services = declaration.services;
      if (!loader::addDeclaration(std::move(declaration), declarations_, error)) {
        printf("%.*s conflicts with another manifest: %s.\n", static_cast<int>(payload.path.size()),
               payload.path.data(), error.c_str());
        continue;
      }

      printf("%.*s declares %s providing", static_cast<int>(payload.path.size()),
             payload.path.data(), program.c_str());
      for (const auto &service : services) {
        printf(" %s", service.c_str());
      }

      printf(".\n");
    }
  }

  // Starts a program and keeps what belongs to it.
  //
  // A service gets the channel its callers will arrive on, which is what makes it a service rather
  // than a program that happens to be running. Null rather than a raised failure, because asking
  // for a name the archive does not carry is an ordinary thing for a program to do.
  Session *start(const char *name, bool service,
                 desktop::SystemRights systemRights = desktop::SystemRights::kNone) {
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
      session->name = name;

      buildProcess(archive_, service ? kServicesDirectory : kAppsDirectory, name, registry.second,
                   provided.second, system, session->launched);

      // Only now, because until the process is built there is a path on which the session is
      // dropped, and a channel this had already moved into it is one nothing would close.
      session->channel = std::move(registry.first);
      session->provider = std::move(provided.first);

      // The program can now ask for what it was just shown how to ask for. Started after the
      // process is, rather than before, only because there is nothing to read until there is
      // somebody to write: a channel holds what arrives either way.
      session->server = std::make_unique<desktop::rpc::ServiceRegistry::Server>(
          executor_, session->channel.handle(), *this);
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
      printf("Starting %s failed: %s.\n", name, thrown.what());
      return nullptr;
    }
  }

  desktop::base::rpc::Handled open(OpenContext context) override {
    std::string name = context.params().getName().cStr();

    // The loader answers this one itself, so there is nobody to ask. A service registry does not
    // send a message to itself to learn what it already knows.
    if (name == kLoaderService) {
      auto pair = desktop::base::Channel::create();

      Connection connection;
      connection.channel = std::move(pair.first);
      connection.server = std::make_unique<desktop::rpc::Loader::Server>(
          executor_, connection.channel.handle(), *this);
      connection.server->start();
      local_.push_back(std::move(connection));

      // Released because the reply moves it to the caller.
      context.handles.service = pair.second.release();
      context.reply();
      co_return;
    }

    auto declaration = declarationFor(name);
    if (!declaration) {
      printf("Nothing declares a service called %s.\n", name.c_str());
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    // Started because somebody asked for it, which is the whole point of declaring rather than
    // registering: nothing had to have run before this to make the name mean something.
    auto instance = running(declaration->program);
    if (!instance) {
      printf("%s is not running, so opening %s starts it.\n", declaration->program.c_str(),
             name.c_str());

      instance = start(declaration->program.c_str(), true, declaration->system);
      if (!instance) {
        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }
    }

    auto pair = desktop::base::Channel::create();

    // The service is told, rather than listening: it is handed this caller's end and answers when
    // it has taken it. Awaiting the reply is what makes open mean the service accepted, rather than
    // meaning a message was written at something that may never read it.
    //
    // The wait is safe even against a process that has not started yet -- a channel holds what is
    // written to it whether or not anything is reading -- and a process that dies instead of
    // answering closes its end, which ends the reader and fails this with it.
    auto request = instance->provided->connectRequest();
    request.handles.client = pair.second.handle();

    auto response = co_await request.send();
    if (!response.ok()) {
      printf("%s would not take a caller: %ld.\n", declaration->program.c_str(),
             static_cast<long>(response.status()));

      // Both ends go on the way out. The far one is gone if the call was written and still here if
      // it was not, and closing what has already gone is answered rather than fatal -- which is
      // exactly why letting the wrappers do it covers both.
      context.fail(response.status());
      co_return;
    }

    // Written, so the far end is the service's now. Released rather than left to be closed, which
    // would only be answered with kBadFile.
    pair.second.release();

    context.handles.service = pair.first.release();
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled launch(LaunchContext context) override {
    auto requested = context.params().getName();
    printf("A program asked for %s to be started.\n", requested.cStr());

    auto session = start(requested.cStr(), false);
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

private:
  // The name the loader answers itself. Not declared by a manifest, because the program providing
  // it is this one and it is already running.
  static constexpr const char *kLoaderService = "loader";

  // A package manifest is a file in the manifest directory whose name ends this way. By suffix
  // rather than by a list somewhere, so that adding a service is adding a file.
  static bool isManifest(std::string_view name) {
    return name.size() > 5 && name.substr(name.size() - 5) == ".json";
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

  // The running instance of a program, or null. A scan of a handful, which is cheaper than the map
  // that would avoid it -- and it answers from the sessions themselves rather than from a pointer
  // kept beside the declaration, so there is no second place for a collected session to be
  // remembered in.
  Session *running(const std::string &program) {
    for (const auto &session : sessions_) {
      if (!session->ended && (session->name == program)) {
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
      printf("Waiting for %s failed with %ld.\n", session->name.c_str(), static_cast<long>(status));
    } else {
      // Caught rather than allowed out. This is a detached task, whose promise sends an escaped
      // exception to std::terminate, so nothing in here may raise past this point.
      try {
        code = session->launched.process.exitCode();
      } catch (const std::exception &thrown) {
        printf("Reading the exit code of %s failed: %s.\n", session->name.c_str(), thrown.what());
      }
    }

    printf("%s exited with code %ld.\n", session->name.c_str(), code);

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
      printf("Collected the session of %s.\n", session->name.c_str());
      return true;
    });
  }

  // One connection to the loader's own Loader interface. The channel is here beside the server
  // because a Server does not own the channel it reads, and is declared first so that it is
  // destroyed after it.
  struct Connection {
    desktop::base::Channel channel;
    std::unique_ptr<desktop::rpc::Loader::Server> server;
  };

  desktop::base::Executor &executor_;
  const Archive &archive_;
  std::vector<loader::Declaration> declarations_;
  std::vector<std::unique_ptr<Session>> sessions_;

  // Connections to the loader's own Loader interface, which belong to nobody else and so are kept
  // here. Collected when their loops end, which is when the process that opened them went.
  std::vector<Connection> local_;
};
} // namespace

int main(int, char *argv[], char *[]) {
  printf("%s is running.\n", argv[0]);

  Archive archive;

  // The one place the loader has nothing to fall back on: without the archive there is nothing to
  // start and nobody to tell.
  try {
    archive = mapArchive();
  } catch (const std::exception &thrown) {
    printf("There is no boot archive to load anything out of: %s.\n", thrown.what());
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    printf("The loader has no port to run on.\n");
    return 1;
  }

  LoaderService service(executor, archive);
  service.readManifests();

  if (!service.start(kProgram, false)) {
    return 1;
  }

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

  printf("The loader's loop ended, which it should not have.\n");
  return 1;
}
