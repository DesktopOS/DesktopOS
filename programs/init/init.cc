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

// The first user mode program. It is statically linked against the base library, which supplies the
// entry point and everything under it; there is no C library and no dynamic loader. Returning from
// main exits the process with the returned value.

int main() {
  desktop::base::write("Hello from user mode.\n");
  return 0;
}
