/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   What toybox has to be told before it reads its own headers
 *   toybox port
 **********************************************************/
#pragma once

// Force included ahead of every toybox source, which is what makes the two things below happen
// before lib/portability.h rather than after it.
//
// **The includes are not decoration.** portability.h supplies its own values for a list of
// constants it guards with #ifndef -- O_DIRECT, O_CLOEXEC, the AT_* family, SCHED_RESET_ON_FORK,
// RLIMIT_RTTIME -- on the assumption that an old build environment might not have them. Reached
// before the headers that define them, every one of those guards fires and toybox ends up with a
// value the C library disagrees with: O_DIRECT becomes 0x4000 here and 040000 in mlibc, and an
// open() would be handed a flag word neither side reads the same way. Including them first is
// what lets the guards do what they were written to do.
#include <fcntl.h>
#include <sched.h>
#include <sys/resource.h>

// lib/portability.h declares statfs_bsize(), statfs_frsize() and fs_type_name() over `struct
// statfs` whatever the system is, and only Linux gives it a definition -- <sys/statfs.h> is
// included there under #ifdef __linux__. So the type has to come from here or those are three
// uses of an incomplete type.
//
// ports/toybox/compat.c fills one in now, out of statvfs() -- so this and the first-party df read
// the same numbers rather than two. f_type stays zero: it is the Linux spelling's format code, and
// a volume's format here is the service that claimed it rather than a number somebody keeps a table
// of.
struct statfs {
  unsigned long f_type;
  unsigned long f_bsize;
  unsigned long f_frsize;
  unsigned long long f_blocks, f_bfree, f_bavail, f_files, f_ffree;
  struct {
    int __val[2];
  } f_fsid;
};

// Neither is a name the C library carries; statvfs() underneath them is. ports/toybox/compat.c
// answers both in terms of it.
int statfs(const char *__path, struct statfs *__buf);
int fstatfs(int __fd, struct statfs *__buf);

// A BSD spelling of "set both speeds", which mlibc keeps behind its BSD option. lib/tty.c calls
// it; ports/toybox/compat.c has it.
#include <termios.h>
int cfsetspeed(struct termios *__termios, speed_t __speed);

// DesktopOS file systems carry no extended attributes. cp.c still names Toybox's portability
// wrappers unconditionally, even though it only calls them for --preserve=xattr/context, so the
// port supplies the empty/unsupported answers in portability.c.
#include <sys/types.h>
ssize_t xattr_fget(int __fd, const char *__name, void *__value, size_t __size);
ssize_t xattr_flist(int __fd, char *__list, size_t __size);
ssize_t xattr_fset(int __fd, const char *__name, const void *__value, size_t __size, int __flags);

// mlibc provides memmem, but its declaration is a GNU extension and this port deliberately builds
// against the POSIX surface. Hexedit uses the function without needing every other GNU declaration.
void *memmem(const void *haystack, size_t haystackLength, const void *needle, size_t needleLength);

// Give up the controlling terminal. There is no controlling terminal to give up and no tty layer
// to ask -- ioctl() answers ENOTTY for every request it does not know, which is what this becomes.
// The name is defined here rather than in <sys/ioctl.h> because that header says what the system
// implements, and this is not one of them.
#ifndef TIOCNOTTY
#define TIOCNOTTY 0x5422
#endif
