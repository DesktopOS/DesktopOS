/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System initialization process
 *   Desktop Core Program
 **********************************************************/
#include <base/console.h>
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
// What it does is deliberately four different things rather than four greetings, so that a boot
// exercises each piece the C library rests on: the arguments come off the initial stack the kernel
// laid out, printf goes through buffered output and thread local errno, malloc exercises the
// anonymous memory system call the heap is built on, and clock_gettime is the one call that reads
// something back out of the kernel.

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

  return 0;
}
