/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Loader
 *   Desktop Loader
 **********************************************************/
#include "image.h"

#include <base/channel.h>
#include <base/handle.h>
#include <base/pageset.h>
#include <base/port.h>
#include <base/process.h>
#include <base/system/object.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <base/vmar.h>
#include <desktop/types.h>
#include <stdio.h>
#include <string.h>

// The first user mode program. The kernel starts this one, having copied it into a fresh address
// space itself, and it starts everything else: given a name in the boot archive it makes a process,
// places the image's segments in that process's memory, builds the stack the C library expects and
// lets the first thread go.
//
// The kernel is not involved in any of that. kernel/process/loader.cpp knows how to start exactly
// one static image and is meant to stay that way; everything here is ordinary system calls made
// against handles to somebody else's process.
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
    printf("Sending the framebuffer failed with %ld.\n", static_cast<long>(error));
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

void release(Launched &launched) {
  desktop::base::handleClose(launched.stack);
  desktop::base::handleClose(launched.image);
  desktop::base::handleClose(launched.space);
}

// Builds a process out of an image and starts it. The handles it is built holding are the caller's
// to have prepared.
bool launch(const Archive &archive, const char *name, desktop::ChannelHandle peer,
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

// Waits for a process to end and reports how. A binding on a port, because that is how anything in
// this system is told that something became signalled, and a process becomes signalled once.
long waitFor(desktop::ProcessHandle process) {
  desktop::PortHandle port;
  auto error = desktop::base::portCreate(&port);
  if (failed(error)) {
    printf("portCreate failed with %ld.\n", static_cast<long>(error));
    return -1;
  }

  error = desktop::base::objectWaitAsync(process, port, 0, 0);
  if (failed(error)) {
    printf("Waiting on the process failed with %ld.\n", static_cast<long>(error));
    return -1;
  }

  desktop::PortPacket packet{};
  size_t count = 1;
  error = desktop::base::portWait(port, &packet, &count, -1);
  if (failed(error)) {
    printf("portWait failed with %ld.\n", static_cast<long>(error));
    return -1;
  }

  long code = -1;
  error = desktop::base::processGetExitCode(process, &code);
  if (failed(error)) {
    printf("processGetExitCode failed with %ld.\n", static_cast<long>(error));
    return -1;
  }

  desktop::base::handleClose(port);
  return code;
}
} // namespace

int main(int, char *argv[], char *[]) {
  printf("%s is running.\n", argv[0]);

  Archive archive{};
  if (!mapArchive(archive)) {
    return 1;
  }

  // Both ends before the process, because one of them has to be in hand when it is created and the
  // other is what the loader keeps in order to say anything to it.
  desktop::ChannelHandle mine;
  desktop::ChannelHandle peer;
  auto error = desktop::base::channelCreate(&mine, &peer);
  if (failed(error)) {
    printf("channelCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  if (!sendBootstrap(mine)) {
    return 1;
  }

  Launched launched{};
  if (!launch(archive, kProgram, peer, launched)) {
    return 1;
  }

  auto code = waitFor(launched.process);
  printf("%s exited with code %ld.\n", kProgram, code);

  // Only now. Everything the process was running on was held by the handles here, so releasing them
  // any earlier is releasing memory out from under something still using it.
  release(launched);
  desktop::base::handleClose(launched.process);
  desktop::base::handleClose(mine);

  return code ? 1 : 0;
}
