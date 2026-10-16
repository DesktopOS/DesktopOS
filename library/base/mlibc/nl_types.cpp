/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Message catalogs
 *   Desktop Base Library
 **********************************************************/
#include <errno.h>
#include <nl_types.h>

// The system installs no message catalogs, so there is never one to open. catopen fails as POSIX
// says a missing catalog does, and catgets gives back the caller's own text, which is what a
// program shows when a catalog lacks a message. libc++'s std::messages reaches these.
extern "C" {
nl_catd catopen(const char *, int) {
  errno = ENOENT;
  return reinterpret_cast<nl_catd>(-1);
}

char *catgets(nl_catd, int, int, const char *fallback) {
  errno = EBADF;
  return const_cast<char *>(fallback);
}

int catclose(nl_catd) {
  errno = EBADF;
  return -1;
}
}
