/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System initialization process
 *   Desktop Core Program
 **********************************************************/
#include <base/addressspace.h>
#include <base/console.h>
#include <base/handle.h>
#include <base/memory.h>
// For the declaration of main. A program cannot just define one: see the comment on it there.
#include <base/process.h>
#include <base/system/console.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <base/vmar.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// The first user mode program. It is statically linked against the base library, which supplies the
// entry point, the C library and everything under it; there is no dynamic loader. Returning from
// main exits the process with the returned value.
//
// What it does is deliberately five different things rather than five greetings, so that a boot
// exercises each piece the C library rests on: the arguments come off the initial stack the kernel
// laid out, printf goes through buffered output and thread local errno, malloc exercises the
// anonymous memory system call the heap is built on, clock_gettime is the one call that reads
// something back out of the kernel, and handleClose is the one that reaches the handle table.

// Exercises reservations and the memory that comes out of them.
//
// The interesting property is that none of it is backed until it is read or written: vmarAlloc
// records what the addresses are for and the page fault handler produces the pages. So the first
// read below is the demand path running, and it has to see zeroes -- which is what the C library
// depends on for a thread control block it reads before it writes.
static int useMemory() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kRegionSize = 4 * kPageSize;

  desktop::VmarHandle libraryVmar;
  auto error = desktop::base::processVmar(&libraryVmar);
  if (error != desktop::SystemCallError::kSuccess) {
    printf("processVmar failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  printf("The C library allocates out of reservation %llu.\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(libraryVmar)));

  // A reservation of this program's own, in its own address space. Both handles have to be closed:
  // the one processVmar hands back belongs to the base library, this one does not.
  desktop::AddressSpaceHandle space;
  error = desktop::base::addressSpaceCurrent(&space);
  if (error != desktop::SystemCallError::kSuccess) {
    printf("addressSpaceCurrent failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  uintptr_t reserved = 0;
  desktop::VmarHandle vmar;
  error = desktop::base::vmarReserve(space, 64 * kPageSize, &reserved, &vmar);
  if (error != desktop::SystemCallError::kSuccess) {
    printf("vmarReserve failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  printf("Reserved %llu pages at %p, handle %llu.\n", 64ull, reinterpret_cast<void *>(reserved),
         static_cast<unsigned long long>(static_cast<uint64_t>(vmar)));

  uintptr_t start = 0;
  error = desktop::base::vmarAlloc(vmar, 0, kRegionSize, &start);
  if (error != desktop::SystemCallError::kSuccess) {
    printf("vmarAlloc failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Read before write. Nothing is mapped here yet, so this is a page fault the kernel resolves, and
  // the value proves the page it produced was a fresh one rather than somebody's old contents.
  auto memory = reinterpret_cast<unsigned char *>(start);
  printf("Allocated %p, which reads as %u before anything writes to it.\n",
         reinterpret_cast<void *>(start), memory[0]);

  strcpy(reinterpret_cast<char *>(memory + kPageSize), "Written to demand paged memory.");
  printf("%s\n", reinterpret_cast<char *>(memory + kPageSize));

  // Allocating over memory that is already allocated is not an error and does not disturb it: the
  // pages already spoken for are skipped rather than replaced, which is what the second page below
  // still holding its string shows.
  uintptr_t again = 0;
  error = desktop::base::vmarAlloc(vmar, start + kPageSize, kRegionSize, &again);
  printf("Allocating across what is already there: %ld, at %p, which still says \"%s\".\n",
         static_cast<long>(error), reinterpret_cast<void *>(again),
         reinterpret_cast<char *>(memory + kPageSize));

  // A start outside the reservation is kOutOfBounds, which is ERANGE, which is 34; one that is not
  // page aligned is kInvalid, which is EINVAL, which is 22.
  uintptr_t rejected = 0;
  printf(
      "Allocating outside the reservation: %ld. Unaligned: %ld.\n",
      static_cast<long>(desktop::base::vmarAlloc(vmar, reserved + (1 << 20), kPageSize, &rejected)),
      static_cast<long>(desktop::base::vmarAlloc(vmar, start + 1, kPageSize, &rejected)));

  // A pointer into memory that has never been touched, handed to the kernel as somewhere to put a
  // result. The kernel reaches user memory through its own mapping of the page rather than through
  // this address space, so it has to take the fault the program would have taken; without that this
  // is an unmapped page and the call is EFAULT.
  auto written = reinterpret_cast<size_t *>(start + 2 * kPageSize);
  const char message[] = "A result written into a page nothing has touched.\n";
  error = desktop::base::write(1, message, sizeof(message) - 1, written);
  printf("Writing through an untouched page: %ld, %llu bytes.\n", static_cast<long>(error),
         static_cast<unsigned long long>(*written));

  // Releasing gives the addresses back rather than only the pages, so the next allocation of the
  // same size lands in the same place.
  printf("Releasing it: %ld.\n",
         static_cast<long>(desktop::base::vmarFree(vmar, start, 5 * kPageSize)));

  uintptr_t reused = 0;
  error = desktop::base::vmarAlloc(vmar, 0, kRegionSize, &reused);
  printf("Allocating again: %ld, at %p, which is %s the first address.\n", static_cast<long>(error),
         reinterpret_cast<void *>(reused), (reused == start) ? "the same as" : "different from");

  // And the page is zero again, because releasing it released the page behind it too.
  printf("It reads as %u.\n", *reinterpret_cast<unsigned char *>(reused));

  printf("Closing the reservation: %ld, and the address space: %ld.\n",
         static_cast<long>(desktop::base::handleClose(vmar)),
         static_cast<long>(desktop::base::handleClose(space)));

  // The handle named the only reference to the reservation, so it names nothing now and neither
  // does the memory that came out of it. Touching that memory would kill this thread, which is
  // correct and not something a program that wants to keep running should demonstrate.
  printf("Allocating from the closed reservation: %ld.\n",
         static_cast<long>(desktop::base::vmarAlloc(vmar, 0, kPageSize, &rejected)));

  return 0;
}

// Exercises process and thread creation. There is no way to put a program into the child yet --
// that needs memory calls that take an address space handle, which is what the address space object
// exists to make possible -- so what is checked here is the shape of the calls rather than a child
// that runs: two handles come back from a table that had nothing in it, a thread can be created in
// a process that is not this one, and closing the handles is what destroys both.
//
// The thread is deliberately started with an entry point that is not mapped. It faults in ring
// three, which is the child's problem and not the system's, and the fault is the only evidence
// available that the thread really did begin executing where it was told to.
static int createChildProcess() {
  const char name[] = "Child";
  desktop::ProcessHandle process;
  desktop::AddressSpaceHandle addressSpace;

  auto error = desktop::base::processCreate(name, sizeof(name) - 1, &process, &addressSpace);
  if (error != desktop::SystemCallError::kSuccess) {
    printf("processCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  printf("Created a process: handle %llu, address space handle %llu.\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(process)),
         static_cast<unsigned long long>(static_cast<uint64_t>(addressSpace)));

  desktop::ThreadHandle thread;
  error = desktop::base::threadCreate(process, reinterpret_cast<void *>(0x10000),
                                      reinterpret_cast<void *>(0x20000), nullptr, &thread);
  if (error != desktop::SystemCallError::kSuccess) {
    printf("threadCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  printf("Created a thread in it: handle %llu.\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(thread)));

  // The kernel refuses an entry point or a stack outside user space, which is the check that keeps
  // a bad value out of the iretq that would otherwise fault with a kernel code segment.
  desktop::ThreadHandle rejected;
  error = desktop::base::threadCreate(process, reinterpret_cast<void *>(0xffffffff80000000),
                                      reinterpret_cast<void *>(0x20000), nullptr, &rejected);
  printf("Creating a thread outside user space: %ld.\n", static_cast<long>(error));

  error = desktop::base::threadStart(thread);
  printf("Starting the thread: %ld.\n", static_cast<long>(error));

  // Starting it twice is the state check, not a second thread.
  printf("Starting it again: %ld.\n", static_cast<long>(desktop::base::threadStart(thread)));

  printf("Closing the child's handles: %ld, %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(thread)),
         static_cast<long>(desktop::base::handleClose(process)),
         static_cast<long>(desktop::base::handleClose(addressSpace)));

  // Create and close enough processes to reuse the slots the three above just gave back. A handle
  // is a slot and a generation, and the generation is what makes a stale handle name nothing rather
  // than whatever later took its place -- so the interesting result is the same low bits with a
  // higher count in the high ones.
  desktop::ProcessHandle first;
  desktop::ProcessHandle last;
  for (int i = 0; i < 32; ++i) {
    desktop::ProcessHandle each;
    desktop::AddressSpaceHandle space;
    if (desktop::base::processCreate(name, sizeof(name) - 1, &each, &space) !=
        desktop::SystemCallError::kSuccess) {
      printf("processCreate failed on iteration %d.\n", i);
      return 1;
    }

    if (!i) {
      first = each;
    }

    last = each;
    desktop::base::handleClose(each);
    desktop::base::handleClose(space);
  }

  printf("Reusing handle slots: first %llu, last %llu.\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(first)),
         static_cast<unsigned long long>(static_cast<uint64_t>(last)));

  // The last handle named a process that has been closed, so it names nothing now.
  printf("Closing it again: %ld.\n", static_cast<long>(desktop::base::handleClose(last)));

  return 0;
}

int main(int argc, char *argv[], char *[]) {
  printf("Hello from user mode, running %s with %d argument(s).\n", argv[0], argc);

  auto greeting = static_cast<char *>(malloc(64));
  if (!greeting) {
    desktop::base::write("malloc failed.\n");
    return 1;
  }

  strcpy(greeting, "Allocated from the heap.");
  printf("%s\n", greeting);
  free(greeting);

  timespec now;
  if (clock_gettime(CLOCK_REALTIME, &now)) {
    desktop::base::write("clock_gettime failed.\n");
    return 1;
  }

  timespec since;
  clock_gettime(CLOCK_MONOTONIC, &since);
  printf("%lld seconds since the epoch, %lld since boot.\n", static_cast<long long>(now.tv_sec),
         static_cast<long long>(since.tv_sec));

  // Three handles that name nothing. What is being checked is that the call refuses them rather
  // than acting on whatever the value happens to index: zero, which a caller who never initialised
  // the value passes; a well formed handle for slot zero, generation one, which nothing has ever
  // filled; and a value too wide to be a handle at all. All three are kBadFile, which is EBADF,
  // which is 9.
  printf("Closing handles named nothing: %ld, %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(desktop::Handle(0))),
         static_cast<long>(desktop::base::handleClose(desktop::Handle(0x10000))),
         static_cast<long>(desktop::base::handleClose(desktop::Handle(0x100000000))));

  if (auto result = useMemory()) {
    return result;
  }

  return createChildProcess();
}
