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
#include <base/executor.h>
#include <base/handle.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <base/vmar.h>
#include <desktop/types.h>
#include <directory.rpc.h>
#include <loader.rpc.h>
#include <memory>
#include <stdio.h>
#include <string.h>
#include <string_view>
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

// The text mode framebuffer, which is at a fixed physical address and is not RAM at all. Only the
// process the kernel started may make a pageset over memory the system never allocated, so this is
// made here and handed on -- which is the shape everything privileged will have: the loader holds
// it and passes what it decides to pass.
constexpr uintptr_t kTextBuffer = 0xb8000;

bool failed(SystemCallError error) { return error != SystemCallError::kSuccess; }

// The boot archive, mapped where this process can read it, and the handle its pages are named by.
// Both are kept: the mapping is for reading headers, and the handle is what segments are mapped out
// of into the processes being built.
//
// The reservation is kept for the same reason anything holds one -- it is the mapping, rather than
// something the mapping outlives -- and it is never released, because there is no moment when the
// loader is finished with the archive.
struct Archive {
  desktop::PagesetHandle pageset;
  desktop::VmarHandle vmar;
  const void *base;
  size_t size;
};

bool mapArchive(Archive &archive) {
  size_t extent = 0;
  auto error = desktop::base::pagesetBootArchive(&archive.pageset, &extent);
  if (failed(error)) {
    printf("There is no boot archive to load anything out of: %ld.\n", static_cast<long>(error));
    return false;
  }

  uintptr_t reserved = 0;
  error =
      desktop::base::vmarReserve(desktop::kCurrentAddressSpace, extent, &reserved, &archive.vmar);
  if (failed(error)) {
    printf("Reserving somewhere to read the archive failed with %ld.\n", static_cast<long>(error));
    return false;
  }

  desktop::VmarMapRequest request{};
  request.vmar = archive.vmar;
  request.size = extent;
  request.protection = static_cast<long>(desktop::MemoryPermissions::kRead);
  request.cacheAttributes = static_cast<long>(desktop::MemoryCache::kWriteBack);
  request.pageset = archive.pageset;

  uintptr_t start = 0;
  error = desktop::base::vmarMap(&request, &start);
  if (failed(error)) {
    printf("Mapping the boot archive failed with %ld.\n", static_cast<long>(error));
    return false;
  }

  archive.base = reinterpret_cast<const void *>(start);
  archive.size = extent;

  printf("The boot archive is %llu bytes, mapped at %p.\n", static_cast<unsigned long long>(extent),
         archive.base);

  return true;
}

// Everything the new process is given before it runs. The channel is the only handle it starts
// with, and the framebuffer arrives over it -- which is the point of the arrangement: what a
// process may do is what it was handed, and it was handed one thing.
bool sendBootstrap(desktop::ChannelHandle channel) {
  desktop::PagesetHandle framebuffer;
  auto error = desktop::base::pagesetCreatePhysical(kTextBuffer, loader::kPageSize, &framebuffer);
  if (failed(error)) {
    printf("pagesetCreatePhysical failed with %ld.\n", static_cast<long>(error));
    return false;
  }

  // Queued before the process is started rather than after, so that there is no moment where the
  // program is running and the thing it is going to ask for is not there yet. A channel holds what
  // is written to it whether or not anything is reading.
  const desktop::Handle handles[] = {framebuffer};
  error = desktop::base::channelWrite(channel, nullptr, 0, handles, 1);
  if (failed(error)) {
    // A write that failed moved nothing, so this is still here to close.
    printf("Sending the framebuffer failed with %ld.\n", static_cast<long>(error));
    desktop::base::handleClose(framebuffer);
    return false;
  }

  return true;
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
  desktop::ProcessHandle process;
  desktop::AddressSpaceHandle space;
  desktop::VmarHandle image;
  desktop::VmarHandle stack;
};

// Everything the loader holds for one program it started: the process, its memory, and the channel
// it was created holding with a server reading it.
//
// Held in a vector of pointers rather than of these, so that the address of one is stable. Two
// coroutines refer to one of these for as long as it exists -- the server's loop and the reaper --
// and a vector that grew underneath them would move what they are holding.
struct Session {
  // The program, which is its archive entry. Its own copy rather than the caller's, because what
  // asked for it is gone long before it ends and this is what says which one ended -- and because
  // it is what a later open matches against to find this instance already running.
  std::string name;

  Launched launched;

  // The loader's end of the directory channel, and the server reading it. This is the process
  // asking the loader for things.
  desktop::ChannelHandle channel;
  std::unique_ptr<desktop::rpc::Directory::Server> server;

  // The other direction, for a program some manifest declared: the loader's end of the channel its
  // callers arrive on, and the client that says connect over it. Absent for a program that provides
  // nothing.
  desktop::ChannelHandle provider;
  std::unique_ptr<desktop::base::rpc::Client> transport;
  std::unique_ptr<desktop::rpc::Provider::Client> provided;

  // Set once the process has ended and everything it was running on has been given back. What is
  // left of the session at that point is the two loops, neither of which can be destroyed until it
  // has noticed its channel go.
  bool ended = false;
};

// Builds a process out of an image and starts it. The handles it is built holding are the caller's
// to have prepared: the directory every process gets, and for a service the channel its callers
// will arrive on.
bool buildProcess(const Archive &archive, const char *name, desktop::ChannelHandle directory,
                  desktop::ChannelHandle provider, Launched &launched) {
  loader::Payload payload{};
  if (!loader::findPayload(archive.base, archive.size, name, payload)) {
    printf("The boot archive has no entry named %s.\n", name);
    return false;
  }

  printf("Loading %s: %llu bytes at offset %llu in the archive.\n", name,
         static_cast<unsigned long long>(payload.size),
         static_cast<unsigned long long>(payload.offset));

  // The far ends go in as the process is made. It is the one moment a handle can be put into a
  // table that is not this process's, and everything the program is ever given afterwards arrives
  // over what goes in here.
  desktop::Handle handles[] = {directory, provider};
  size_t count = provider.isValid() ? 2 : 1;
  auto error = desktop::base::processCreate(name, strlen(name), handles, count, &launched.process,
                                            &launched.space);
  if (failed(error)) {
    printf("processCreate failed with %ld.\n", static_cast<long>(error));
    return false;
  }

  // What each channel is called over there, which is a number that means nothing here. The program
  // reads them off its own initial stack.
  loader::Bootstrap bootstrap;
  bootstrap.directory = static_cast<uint64_t>(handles[0]);
  if (count > 1) {
    bootstrap.provider = static_cast<uint64_t>(handles[1]);
  }

  loader::Layout layout{};
  error = loader::placeImage(launched.space, archive.pageset, payload, layout, launched.image);
  if (failed(error)) {
    return false;
  }

  uintptr_t stackTop = 0;
  error = loader::buildStack(launched.space, layout, name, bootstrap, stackTop, launched.stack);
  if (failed(error)) {
    printf("Building the initial stack failed with %ld.\n", static_cast<long>(error));
    return false;
  }

  printf(
      "%s is at %llx-%llx, entered at %llx with a stack at %llx, holding %llu and %llu.\n", name,
      static_cast<unsigned long long>(layout.base), static_cast<unsigned long long>(layout.limit),
      static_cast<unsigned long long>(layout.entryPoint), static_cast<unsigned long long>(stackTop),
      static_cast<unsigned long long>(bootstrap.directory),
      static_cast<unsigned long long>(bootstrap.provider));

  desktop::ThreadHandle thread;
  error = desktop::base::threadCreate(launched.process, reinterpret_cast<void *>(layout.entryPoint),
                                      reinterpret_cast<void *>(stackTop), nullptr, &thread);
  if (failed(error)) {
    printf("threadCreate failed with %ld.\n", static_cast<long>(error));
    return false;
  }

  error = desktop::base::threadStart(thread);
  if (failed(error)) {
    printf("threadStart failed with %ld.\n", static_cast<long>(error));
    return false;
  }

  // The thread runs whether or not anything still names it, so this handle has done its work. The
  // reservations have not: they are the process's memory rather than a step in building it, and go
  // when the process does.
  desktop::base::handleClose(thread);
  return true;
}

// What the loader does, both for itself and for whoever asks.
//
// It answers two interfaces. Directory is what every process is created holding and is how anything
// reaches anything: a name goes in and a channel comes back, and the program that provides that
// name is started if it was not running. Loader is one of the services reachable that way, and is
// how a program asks for another to be started outright.
//
// One object for both because they are one question. A program started because the kernel said so,
// a program started because another asked, and a program started because somebody opened a name it
// declared are all built by the same path; what differs is only who was told about it afterwards.
class LoaderService : public desktop::rpc::Loader::Service,
                      public desktop::rpc::Directory::Service {
public:
  LoaderService(desktop::base::Executor &executor, const Archive &archive)
      : executor_(executor), archive_(archive) {}

  // Loads the object graph of every shared object in the archive into a process of its own, and
  // takes it apart again.
  //
  // Nothing runs. What this exercises is the whole of the loader's dynamic half short of running:
  // every soname resolving to an entry, every dynamic section parsing, the graph coming out in
  // dependency order, each object being placed and its segments mapped, and every relocation being
  // applied through the pagesets this process fills before handing them over.
  //
  // The names it reports as unanswered are the point rather than a fault. A graph rooted at a
  // library is incomplete by construction: what libbase.so leaves undefined is the runtime, and the
  // runtime lives in an executable. Twelve of them is exactly right, and that number changing is
  // the thing to look at.
  //
  // All of this goes when the first program is linked dynamically, that being a better test than
  // this one.
  void checkObjects() {
    loader::eachPayload(
        archive_.base, archive_.size, [&](const char *entry, const loader::Payload &payload) {
          std::string_view name(entry);
          if ((name.size() < 3) || (name.substr(name.size() - 3) != ".so")) {
            return;
          }

          std::vector<loader::Object> objects;
          if (!loader::resolveGraph(archive_.base, archive_.size, payload, entry, objects)) {
            return;
          }

          printf("%s links against", entry);
          for (const auto &object : objects) {
            printf(" %s", object.name.c_str());
          }

          printf(", in that order.\n");

          // A process to put it in, because placing a segment needs an address space that is not
          // this one and there is no such thing as a spare one.
          desktop::ProcessHandle process;
          desktop::AddressSpaceHandle space;
          auto error =
              desktop::base::processCreate(entry, name.size(), nullptr, 0, &process, &space);
          if (failed(error)) {
            printf("  making somewhere to put it failed with %ld.\n", static_cast<long>(error));
            return;
          }

          std::vector<desktop::VmarHandle> reservations;
          uintptr_t entryPoint = 0;
          error = loader::loadGraph(space, archive_.pageset, objects, reservations, entryPoint);
          if (failed(error)) {
            printf("  loading it failed with %ld.\n", static_cast<long>(error));
          } else {
            uintptr_t modules = 0;
            desktop::VmarHandle table;
            if (failed(loader::placeModules(space, objects, modules, table))) {
              printf("  describing it to itself failed.\n");
            } else {
              reservations.push_back(table);
            }
          }

          // Every handle, which is every page of it: the process never had a thread, so nothing is
          // running in what these reservations describe and letting go of them is the whole of
          // taking it apart.
          for (auto reservation : reservations) {
            desktop::base::handleClose(reservation);
          }

          desktop::base::handleClose(space);
          desktop::base::processTerminate(process, 0);
          desktop::base::handleClose(process);
        });
  }

  // What the manifests in the boot archive declare, read once before anything runs.
  //
  // A manifest that does not parse is reported and skipped rather than fatal. One bad file should
  // cost the service it describes and not the machine, and saying so at boot is what makes it
  // findable -- a service that silently did not exist would be discovered as a kNotFound much later
  // and much further away.
  void readManifests() {
    loader::eachPayload(
        archive_.base, archive_.size, [&](const char *entry, const loader::Payload &payload) {
          if (!isManifest(entry)) {
            return;
          }

          loader::Declaration declaration;
          std::string error;
          if (!loader::parseManifest(static_cast<const char *>(payload.base), declaration, error)) {
            printf("%s is not a manifest: %s.\n", entry, error.c_str());
            return;
          }

          printf("%s declares %s providing", entry, declaration.program.c_str());
          for (const auto &service : declaration.services) {
            printf(" %s", service.c_str());
          }

          printf(".\n");
          declarations_.push_back(std::move(declaration));
        });
  }

  // Starts a program and keeps what belongs to it.
  //
  // The framebuffer goes only to the program asked for by name at boot: what a process is given is
  // a decision, and giving every process the screen would be no decision at all. A service also
  // gets the channel its callers will arrive on, which is what makes it a service rather than a
  // program that happens to be running.
  Session *start(const char *name, bool framebuffer, bool service) {
    // Both ends before the process, because one of them has to be in hand when it is created and
    // the other is what the loader keeps in order to answer it.
    desktop::ChannelHandle mine;
    desktop::ChannelHandle peer;
    auto error = desktop::base::channelCreate(&mine, &peer);
    if (failed(error)) {
      printf("channelCreate failed with %ld.\n", static_cast<long>(error));
      return nullptr;
    }

    desktop::ChannelHandle providerMine;
    desktop::ChannelHandle providerPeer;
    if (service) {
      error = desktop::base::channelCreate(&providerMine, &providerPeer);
      if (failed(error)) {
        printf("channelCreate failed with %ld.\n", static_cast<long>(error));
        desktop::base::handleClose(peer);
        desktop::base::handleClose(mine);
        return nullptr;
      }
    }

    // What a launch that does not happen has to give back. Asking for a name the archive does not
    // carry is an ordinary thing for a program to do, and a loader that leaked a channel pair every
    // time one did would be a loader a program could exhaust by asking wrongly.
    //
    // Whatever processCreate took is no longer named here, and closing a handle that has already
    // gone is answered rather than fatal, so this covers a build that failed at any point in it.
    auto abandon = [&](const Launched &launched) {
      desktop::base::handleClose(launched.stack);
      desktop::base::handleClose(launched.image);
      desktop::base::handleClose(launched.space);
      desktop::base::handleClose(launched.process);
      desktop::base::handleClose(providerPeer);
      desktop::base::handleClose(providerMine);
      desktop::base::handleClose(peer);
      desktop::base::handleClose(mine);
      return nullptr;
    };

    if (framebuffer && !sendBootstrap(mine)) {
      return abandon({});
    }

    // Before anything is added, so that what a launch reclaims is whatever the launch before it
    // left behind. Nothing else grows these lists, so sweeping here is what bounds them -- and it
    // happens whether or not this launch succeeds, since a launch that fails is still a moment when
    // the loader was asked something.
    sweep();

    auto session = std::make_unique<Session>();
    session->name = name;
    session->channel = mine;
    session->provider = providerMine;

    if (!buildProcess(archive_, name, peer, providerPeer, session->launched)) {
      return abandon(session->launched);
    }

    // The program can now ask for what it was just shown how to ask for. Started after the process
    // is, rather than before, only because there is nothing to read until there is somebody to
    // write: a channel holds what arrives either way.
    session->server = std::make_unique<desktop::rpc::Directory::Server>(executor_, mine, *this);
    session->server->start();

    // And the loader can now ask it for connections. The call it will make can go before the
    // program has read a byte, for the same reason.
    if (service) {
      session->transport = std::make_unique<desktop::base::rpc::Client>(
          executor_, providerMine, desktop::rpc::Provider::kInterfaceId);
      session->provided = std::make_unique<desktop::rpc::Provider::Client>(*session->transport);
      session->transport->start();
    }

    sessions_.push_back(std::move(session));

    // What gives the process's memory back when it ends. Spawned last, because it names the session
    // and the session is not in the list until here.
    auto started = sessions_.back().get();
    executor_.spawn(reap(started));
    return started;
  }

  desktop::base::rpc::Handled open(OpenContext context) override {
    std::string name = context.params().getName().cStr();

    // The loader answers this one itself, so there is nobody to ask. A directory does not send a
    // message to itself to learn what it already knows.
    if (name == kLoaderService) {
      desktop::ChannelHandle mine;
      desktop::ChannelHandle peer;
      if (auto error = desktop::base::channelCreate(&mine, &peer); failed(error)) {
        context.fail(error);
        co_return;
      }

      auto server = std::make_unique<desktop::rpc::Loader::Server>(executor_, mine, *this);
      server->start();
      local_.push_back(std::move(server));

      context.handles.service = peer;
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

      instance = start(declaration->program.c_str(), false, true);
      if (!instance) {
        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }
    }

    desktop::ChannelHandle mine;
    desktop::ChannelHandle peer;
    if (auto error = desktop::base::channelCreate(&mine, &peer); failed(error)) {
      context.fail(error);
      co_return;
    }

    // The service is told, rather than listening: it is handed this caller's end and answers when
    // it has taken it. Awaiting the reply is what makes open mean the service accepted, rather than
    // meaning a message was written at something that may never read it.
    //
    // The wait is safe even against a process that has not started yet -- a channel holds what is
    // written to it whether or not anything is reading -- and a process that dies instead of
    // answering closes its end, which ends the reader and fails this with it.
    auto request = instance->provided->connectRequest();
    request.handles.client = peer;

    auto response = co_await request.send();
    if (!response.ok()) {
      printf("%s would not take a caller: %ld.\n", declaration->program.c_str(),
             static_cast<long>(response.status()));

      // peer is gone if the call was written and still here if it was not; either way this is what
      // says so, and closing what has already gone is answered rather than fatal.
      desktop::base::handleClose(peer);
      desktop::base::handleClose(mine);
      context.fail(response.status());
      co_return;
    }

    context.handles.service = mine;
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled launch(LaunchContext context) override {
    auto requested = context.params().getName();
    printf("A program asked for %s to be started.\n", requested.cStr());

    auto session = start(requested.cStr(), false, false);
    if (!session) {
      // Nothing distinguishes an archive with no such entry from an image that would not load, at
      // this level: both are the name not naming something startable.
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    // A duplicate, because sending a handle moves it: replying with the one held here would answer
    // the caller and leave the loader unable to name what it had just built. The caller gets every
    // right, which is what it needs to wait for the process and read the code it ended with.
    desktop::ProcessHandle copy;
    auto error = desktop::base::handleDuplicate(session->launched.process,
                                                desktop::ProcessRights::kAll, &copy);
    if (failed(error)) {
      context.fail(error);
      co_return;
    }

    context.handles.process = copy;
    context.reply();
    co_return;
  }

private:
  // The name the loader answers itself. Not declared by a manifest, because the program providing
  // it is this one and it is already running.
  static constexpr const char *kLoaderService = "loader";

  // A manifest is an archive entry whose name ends this way. By suffix rather than by a list
  // somewhere, so that adding a service is adding a file.
  static bool isManifest(const char *name) {
    std::string_view entry(name);
    return entry.size() > 5 && entry.substr(entry.size() - 5) == ".json";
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
    auto status = co_await desktop::base::Awaitable(executor_, session->launched.process);

    long code = -1;
    if (failed(status)) {
      printf("Waiting for %s failed with %ld.\n", session->name.c_str(), static_cast<long>(status));
    } else if (failed(desktop::base::processGetExitCode(session->launched.process, &code))) {
      printf("Reading the exit code of %s failed.\n", session->name.c_str());
    }

    printf("%s exited with code %ld.\n", session->name.c_str(), code);

    // The memory, which is the part worth reclaiming: the reservations are the process's address
    // space, and the last handle naming one is what releases every page in it. Safe now and not one
    // moment sooner -- the process they belonged to has ended.
    desktop::base::handleClose(session->launched.stack);
    desktop::base::handleClose(session->launched.image);
    desktop::base::handleClose(session->launched.space);
    desktop::base::handleClose(session->launched.process);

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
    std::erase_if(local_, [](const std::unique_ptr<desktop::rpc::Loader::Server> &server) {
      return server->finished();
    });

    std::erase_if(sessions_, [](const std::unique_ptr<Session> &session) {
      if (!session->ended || !session->server->finished()) {
        return false;
      }

      if (session->transport && !session->transport->finished()) {
        return false;
      }

      // These ends of the channels, which nothing has read since their far ends closed.
      desktop::base::handleClose(session->provider);
      desktop::base::handleClose(session->channel);
      printf("Collected the session of %s.\n", session->name.c_str());
      return true;
    });
  }

  desktop::base::Executor &executor_;
  const Archive &archive_;
  std::vector<loader::Declaration> declarations_;
  std::vector<std::unique_ptr<Session>> sessions_;

  // Connections to the loader's own Loader interface, which belong to nobody else and so are kept
  // here. Collected when their loops end, which is when the process that opened them went.
  std::vector<std::unique_ptr<desktop::rpc::Loader::Server>> local_;
};
} // namespace

int main(int, char *argv[], char *[]) {
  printf("%s is running.\n", argv[0]);

  Archive archive{};
  if (!mapArchive(archive)) {
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    printf("The loader has no port to run on.\n");
    return 1;
  }

  LoaderService service(executor, archive);
  service.readManifests();
  service.checkObjects();

  if (!service.start(kProgram, true, false)) {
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
