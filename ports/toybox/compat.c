/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   The C library functions toybox needs and mlibc does not build
 *   toybox port
 **********************************************************/
#include "toys.h"

// Three functions, and they are here rather than in ports/toybox/portability.c because they are
// not toybox's per-system file -- they are C library surface. mlibc declares neither statfs()
// nor cfsetspeed() in a configuration that builds only its POSIX option group, and toybox calls
// all three.
//
// This is the arrangement the ioctl() entry point at the bottom of
// library/base/mlibc/sysdeps.cpp already uses: supply the one name a program needs beside the
// C library rather than switching on a whole option group to get it.

// Every other file system query goes through statvfs(), which mlibc has. statfs() is the Linux
// spelling and carries a format type code, which is the part that has no answer here: a volume's
// format is a service that claimed it (services/filesystem/filesystem.capnp), not a number.
int statfs(const char *path, struct statfs *buf) {
  errno = ENOSYS;

  return -1;
}

int fstatfs(int fd, struct statfs *buf) {
  errno = ENOSYS;

  return -1;
}

// Set both speeds at once. There is no serial line under the console -- it is a Stream that draws
// glyphs into a framebuffer -- so this succeeds and changes nothing, which is what tcsetattr()
// underneath it does too.
int cfsetspeed(struct termios *termios, speed_t speed) {
  if (cfsetispeed(termios, speed))
    return -1;

  return cfsetospeed(termios, speed);
}
