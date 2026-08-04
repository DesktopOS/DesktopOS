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

  // Nothing hands out a handle yet, so all three of these name nothing. What is being checked is
  // that the call refuses them rather than acting on whatever the value happens to index: zero,
  // which a caller who never initialised the value passes; a well formed handle for slot zero,
  // generation one, which nothing has ever filled; and a value too wide to be a handle at all. All
  // three are kBadFile, which is EBADF, which is 9.
  printf("Closing handles named nothing: %ld, %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(desktop::Handle(0))),
         static_cast<long>(desktop::base::handleClose(desktop::Handle(0x10000))),
         static_cast<long>(desktop::base::handleClose(desktop::Handle(0x100000000))));

  return 0;
}
