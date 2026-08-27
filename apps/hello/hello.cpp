/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Hello
 *   Desktop Core Program
 **********************************************************/
#include <base/process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// A program that exists to be started by another one.
//
// Test asks the Loader to launch this over RPC and then waits for it, so what matters about it is
// that it is a third image rather than either of them: a Loader that could only start the program
// the kernel told it about would not have been shown to start anything.
//
// It does enough to prove it really ran. Reaching printf at all means the image was placed, the
// stack was built and the C library started; the exit code is what the caller reads back, and being
// an odd number rather than zero is what makes it distinguishable from a process that ended some
// other way.
int main(int argc, char *argv[], char *[]) {
  printf("Hello from %s, started by the Loader on somebody else's behalf.\n", argv[0]);

  // Its own bootstrap channel, which it is given like any other process and does not use. Printed
  // because a handle that is there is the evidence that launching over RPC builds a process the
  // same way as launching directly.
  auto bootstrap = desktop::base::bootstrapChannel();
  printf("It was created holding channel %llu, and has %d argument(s).\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(bootstrap)), argc);

  // Test's explicit-argument launch. The ordinary launch above still arrives with only argv[0];
  // when more were supplied, validate both vectors before reporting the usual success code.
  if ((argc > 1) && ((argc != 3) || strcmp(argv[0], "custom-hello") || strcmp(argv[1], "one") ||
                     strcmp(argv[2], "two") || !getenv("DESKTOP_LOADER_TEST") ||
                     strcmp(getenv("DESKTOP_LOADER_TEST"), "passed"))) {
    return 8;
  }

  constexpr int kExitCode = 7;
  printf("Exiting with %d.\n", kExitCode);
  return kExitCode;
}
