/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   The C library functions toybox needs and mlibc does not build
 *   toybox port
 **********************************************************/
#include "toys.h"

#include <sys/statvfs.h>

// Three functions, and they are here rather than in ports/toybox/portability.c because they are
// not toybox's per-system file -- they are C library surface. mlibc declares neither statfs()
// nor cfsetspeed() in a configuration that builds only its POSIX option group, and toybox calls
// all three.
//
// This is the arrangement the ioctl() entry point at the bottom of
// library/base/mlibc/sysdeps.cpp already uses: supply the one name a program needs beside the
// C library rather than switching on a whole option group to get it.

// Built on statvfs(), which the C library now answers -- see the Statvfs sysdeps in
// library/base/mlibc/sysdeps.cpp and services/stats.md. Rebuilt on it rather than reaching the
// mount table separately, so that this and the first-party df cannot come to different numbers.
//
// f_type is zero and stays zero. It is the Linux spelling's format code, and a volume's format here
// is the service that claimed it rather than a number in a table somebody has to keep -- so the
// honest answer is "nothing to report" rather than an invented constant.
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

// Set both speeds at once. There is no serial line under the console -- it is a Stream that draws
// glyphs into a framebuffer -- so this succeeds and changes nothing, which is what tcsetattr()
// underneath it does too.
int cfsetspeed(struct termios *termios, speed_t speed) {
  if (cfsetispeed(termios, speed))
    return -1;

  return cfsetospeed(termios, speed);
}
