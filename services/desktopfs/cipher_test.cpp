/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs
 *   Desktop Core Program
 **********************************************************/
#include "cipher_vectors.h"

#include <stdio.h>

// desktopfs's cipher against its known answers, on the build machine's AES instructions. The test
// suite checks the same answers on each architecture it runs on.
int main() {
  auto failures = desktop::filesystem::desktopfs::vectors::checkCipher(
      [](const char *what) { fprintf(stderr, "cipher-test: %s.\n", what); });
  return failures ? 1 : 0;
}
