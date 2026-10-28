/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Temporary names
 *   Desktop Base Library
 **********************************************************/
#include <errno.h>
#include <unistd.h>

// mkstemp(), mkostemps(), tmpfile() and mkdtemp(): replaces the six X's of a template with random
// letters and digits, returning 0 or getentropy()'s error. Called from mlibc's stdlib.cpp and
// posix_stdlib.cpp through tools/mlibc-overlay.py. Random names cannot be guessed, and a name made
// in a directory already holding many usually takes one try, where names counted up from 000000
// would take one try for each name already there.
extern "C" int __desktop_temporaryName(char *letters) {
  static constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
  unsigned char random[6];
  if (getentropy(random, sizeof(random)) != 0) {
    return errno;
  }
  for (unsigned i = 0; i < sizeof(random); i++) {
    letters[i] = kAlphabet[random[i] % (sizeof(kAlphabet) - 1)];
  }
  return 0;
}
