/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System initialization process
 *   Desktop Core Program
 **********************************************************/
#include <desktop/console.h>
// For the declaration of main. A program cannot just define one: see the comment on it there.
#include <desktop/process.h>

// The first user mode program. It is statically linked against the core library, which supplies the
// entry point and everything under it; there is no C library and no dynamic loader. Returning from
// main exits the process with the returned value.

int main() {
  desktop::write("Hello from user mode.\n");
  return 0;
}
