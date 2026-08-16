/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Loader
 *   Desktop Loader
 **********************************************************/
#include "image.h"

#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <base/vmar.h>
#include <desktop/types.h>
#include <loader.rpc.h>
#include <memory>
#include <stdio.h>
#include <string.h>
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
  // Its own copy rather than the caller's, because what asked for the program is gone long before
  // the program ends and this is what says which one ended.
  std::string name;

  Launched launched;
  desktop::ChannelHandle channel;
  std::unique_ptr<desktop::rpc::Loader::Server> server;

  // Set once the process has ended and everything it was running on has been given back. What is
  // left of the session at that point is the server, which cannot be destroyed until its own loop
  // has noticed the channel go.
  bool ended = false;
};

// Builds a process out of an image and starts it. The handles it is built holding are the caller's
// to have prepared.
bool buildProcess(const Archive &archive, const char *name, desktop::ChannelHandle peer,
                  Launched &launched) {
  loader::Payload payload{};
  if (!loader::findPayload(archive.base, archive.size, name, payload)) {
    printf("The boot archive has no entry named %s.\n", name);
    return false;
  }

  printf("Loading %s: %llu bytes at offset %llu in the archive.\n", name,
         static_cast<unsigned long long>(payload.size),
         static_cast<unsigned long long>(payload.offset));

  // The far end of the channel goes in as the process is made. It is the one moment a handle can be
  // put into a table that is not this process's, and everything the program is ever given
  // afterwards arrives over what goes in here.
  desktop::Handle handles[] = {peer};
  auto error = desktop::base::processCreate(name, strlen(name), handles, 1, &launched.process,
                                            &launched.space);
  if (failed(error)) {
    printf("processCreate failed with %ld.\n", static_cast<long>(error));
    return false;
  }

  // What the channel is called over there, which is a number that means nothing here. The program
  // reads it off its own initial stack.
  auto bootstrap = static_cast<uint64_t>(handles[0]);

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

  printf("%s is at %llx-%llx, entered at %llx with a stack at %llx, holding handle %llu.\n", name,
         static_cast<unsigned long long>(layout.base),
         static_cast<unsigned long long>(layout.limit),
         static_cast<unsigned long long>(layout.entryPoint),
         static_cast<unsigned long long>(stackTop), static_cast<unsigned long long>(bootstrap));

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
// The service and the thing that starts the first program are one object because they are one
// question: a program started because the kernel said so and a program started because another
// program asked are built by the same path, and the only difference is who was told about it
// afterwards.
class LoaderService : public desktop::rpc::Loader::Service {
public:
  LoaderService(desktop::base::Executor &executor, const Archive &archive)
      : executor_(executor), archive_(archive) {}

  // Starts a program and keeps what belongs to it. The framebuffer goes only to the program that
  // was asked for by name at boot: what a process is given is a decision, and giving every process
  // the screen would be no decision at all.
  Session *start(const char *name, bool framebuffer) {
    // Both ends before the process, because one of them has to be in hand when it is created and
    // the other is what the loader keeps in order to answer it.
    desktop::ChannelHandle mine;
    desktop::ChannelHandle peer;
    auto error = desktop::base::channelCreate(&mine, &peer);
    if (failed(error)) {
      printf("channelCreate failed with %ld.\n", static_cast<long>(error));
      return nullptr;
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
      desktop::base::handleClose(peer);
      desktop::base::handleClose(mine);
      return nullptr;
    };

    if (framebuffer && !sendBootstrap(mine)) {
      return abandon({});
    }

    // Before anything is added, so that what a launch reclaims is whatever the launch before it
    // left behind. Nothing else grows this list, so sweeping here is what bounds it -- and it
    // happens whether or not this launch succeeds, since a launch that fails is still a moment when
    // the loader was asked something.
    sweep();

    auto session = std::make_unique<Session>();
    session->name = name;
    session->channel = mine;

    if (!buildProcess(archive_, name, peer, session->launched)) {
      return abandon(session->launched);
    }

    // The program can now ask for what it was just shown how to ask for. Started after the process
    // is, rather than before, only because there is nothing to read until there is somebody to
    // write: a channel holds what arrives either way.
    session->server = std::make_unique<desktop::rpc::Loader::Server>(executor_, mine, *this);
    session->server->start();

    sessions_.push_back(std::move(session));

    // What gives the process's memory back when it ends. Spawned last, because it names the session
    // and the session is not in the list until here.
    auto started = sessions_.back().get();
    executor_.spawn(reap(started));
    return started;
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

    // The server is not touched. Its loop holds a reference to it and is still suspended on a
    // channel whose far end has just gone with the process; the read that notices has not happened
    // yet, and destroying it before it does leaves a coroutine to wake into freed memory. sweep()
    // collects it once it has.
    session->ended = true;
  }

  // Sessions whose process has gone and whose server has noticed. Both conditions, because they
  // become true at different moments and only the second one makes a server safe to destroy.
  void sweep() {
    std::erase_if(sessions_, [](const std::unique_ptr<Session> &session) {
      if (!session->ended || !session->server->finished()) {
        return false;
      }

      // This end of the channel, which nothing has read since the far end closed.
      desktop::base::handleClose(session->channel);
      printf("Collected the session of %s.\n", session->name.c_str());
      return true;
    });
  }

  desktop::base::Executor &executor_;
  const Archive &archive_;
  std::vector<std::unique_ptr<Session>> sessions_;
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
  if (!service.start(kProgram, true)) {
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
