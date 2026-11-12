/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The C library functions toybox needs and mlibc does not build
 *   toybox port
 **********************************************************/
#include "toys.h"

#include <sys/statvfs.h>
#include <sys/timex.h>

// C library functions toybox needs, kept separate from ports/toybox/portability.c, toybox's
// per-system file. mlibc declares none of statfs(), fstatfs(), cfsetspeed() and adjtimex() when
// only its POSIX option group is built, and toybox calls all four.
//
// This follows the approach of the ioctl() entry point at the end of
// library/base/mlibc/sysdeps.cpp: supply the single function a program needs beside the C library
// rather than enabling a whole option group.

// Built on statvfs(), which the C library implements (see the Statvfs sysdep in
// library/base/mlibc/sysdeps.cpp and services/stats.md), rather than reading the mount table
// separately, so this and the first-party df cannot report different numbers.
//
// f_type is always zero. It is Linux's format code, and a volume's format here is the service that
// claimed it rather than a number from a table, so zero means nothing to report.
static int fromStatvfs(const struct statvfs *from, struct statfs *buf) {
  memset(buf, 0, sizeof(*buf));
  buf->f_bsize = from->f_bsize;
  buf->f_frsize = from->f_frsize;
  buf->f_blocks = from->f_blocks;
  buf->f_bfree = from->f_bfree;
  buf->f_bavail = from->f_bavail;
  buf->f_files = from->f_files;
  buf->f_ffree = from->f_ffree;

  return 0;
}

int statfs(const char *path, struct statfs *buf) {
  struct statvfs room;

  if (statvfs(path, &room))
    return -1;

  return fromStatvfs(&room, buf);
}

int fstatfs(int fd, struct statfs *buf) {
  struct statvfs room;

  if (fstatvfs(fd, &room))
    return -1;

  return fromStatvfs(&room, buf);
}

// Sets both speeds. There is no serial line under the terminal (it is a Stream drawing glyphs into
// a framebuffer), so this succeeds without effect, as tcsetattr() does beneath it.
int cfsetspeed(struct termios *termios, speed_t speed) {
  if (cfsetispeed(termios, speed))
    return -1;

  return cfsetospeed(termios, speed);
}

// Slews the clock, which nothing here does; see ports/toybox/include/sys/timex.h. `sntp -a` is the
// only caller.
int adjtimex(struct timex *buf) {
  (void)buf;
  errno = ENOSYS;

  return -1;
}
