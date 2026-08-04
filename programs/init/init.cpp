/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System initialization process
 *   Desktop Core Program
 **********************************************************/
#include <base/console.h>
#include <base/handle.h>
// For the declaration of main. A program cannot just define one: see the comment on it there.
#include <base/process.h>
#include <base/system/process.h>
#include <base/system/thread.h>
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

  return createChildProcess();
}
