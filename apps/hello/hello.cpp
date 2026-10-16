/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Hello
 *   Desktop Core Program
 **********************************************************/
#include <base/process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// A GNU extension, which <errno.h> declares only under _GNU_SOURCE.
extern "C" char *program_invocation_short_name;

// A program for another program to start.
//
// The test suite asks the Loader to launch this over RPC and waits for it, so it must be a third
// image: a Loader that could only start the program the kernel named would not have shown it can
// start anything.
//
// It does enough to show it ran. Reaching printf means the image was placed, the stack built and
// the C library started; the exit code is what the caller reads back, and an odd nonzero value
// distinguishes it from a process that ended some other way.
int main(int argc, char *argv[], char *[]) {
  // The C library's name for the program rather than argv[0], so the suite's check of this line
  // also checks that the C library recorded it: ports such as Mesa copy it without a null check.
  printf("Hello from %s, started by the Loader.\n",
         program_invocation_short_name ? program_invocation_short_name : "(unnamed)");

  // Its bootstrap channel, provided like any process's and unused. Printed as evidence that
  // launching over RPC builds a process the same way as launching directly.
  auto bootstrap = desktop::base::bootstrapChannel();
  printf("Bootstrap channel %llu, %d argument(s).\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(bootstrap)), argc);

  // The suite's explicit-argument launch. The ordinary launch above has only argv[0]; when more
  // were supplied, validate both vectors before returning the usual exit code.
  if ((argc > 1) && ((argc != 3) || strcmp(argv[0], "custom-hello") || strcmp(argv[1], "one") ||
                     strcmp(argv[2], "two") || !getenv("DESKTOP_LOADER_TEST") ||
                     strcmp(getenv("DESKTOP_LOADER_TEST"), "passed"))) {
    return 8;
  }

  constexpr int kExitCode = 7;
  printf("Exiting with %d.\n", kExitCode);
  return kExitCode;
}
