/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What toybox has to be told before it reads its own headers
 *   toybox port
 **********************************************************/
#pragma once

// Force-included before every toybox source, so the two things below happen before
// lib/portability.h.
//
// The includes matter: portability.h defines fallback values for constants it guards with #ifndef
// (O_DIRECT, O_CLOEXEC, the AT_* family, SCHED_RESET_ON_FORK, RLIMIT_RTTIME) for old build
// environments. Included before the headers that define them, every guard fires and toybox gets
// values the C library disagrees with: O_DIRECT would be 0x4000 here and 040000 in mlibc, so open()
// would receive flags neither side interprets the same way. Including them first lets the guards
// work as intended.
#include <fcntl.h>
#include <sched.h>
#include <sys/resource.h>

// lib/portability.h declares statfs_bsize(), statfs_frsize() and fs_type_name() using `struct
// statfs` on every system, but only Linux defines the type (<sys/statfs.h> is included under #ifdef
// __linux__), so it must be defined here or those are three uses of an incomplete type.
//
// ports/toybox/compat.c fills it in from statvfs(), so this and the first-party df report the same
// numbers. f_type stays zero: it is Linux's format code, and a volume's format here is the service
// that claimed it, not a number in a table.
struct statfs {
  unsigned long f_type;
  unsigned long f_bsize;
  unsigned long f_frsize;
  unsigned long long f_blocks, f_bfree, f_bavail, f_files, f_ffree;
  struct {
    int __val[2];
  } f_fsid;
};

// Neither name exists in the C library; statvfs() beneath them does. ports/toybox/compat.c
// implements both with it.
int statfs(const char *__path, struct statfs *__buf);
int fstatfs(int __fd, struct statfs *__buf);

// A BSD function setting both speeds, which mlibc keeps behind its BSD option. lib/tty.c calls it;
// ports/toybox/compat.c provides it.
#include <termios.h>
int cfsetspeed(struct termios *__termios, speed_t __speed);

// DesktopOS file systems have no extended attributes. cp.c and tar.c reference toybox's portability
// wrappers unconditionally, though they only call them for --preserve=xattr/context and --selinux,
// so portability.c supplies empty or unsupported results.
#include <sys/types.h>
ssize_t xattr_get(const char *__path, const char *__name, void *__value, size_t __size);
ssize_t xattr_lget(const char *__path, const char *__name, void *__value, size_t __size);
ssize_t xattr_fget(int __fd, const char *__name, void *__value, size_t __size);
ssize_t xattr_flist(int __fd, char *__list, size_t __size);
ssize_t xattr_fset(int __fd, const char *__name, const void *__value, size_t __size, int __flags);

// mlibc provides memmem and strcasestr, but declares them as GNU extensions, and this port builds
// against the POSIX surface. hexedit uses the one and wget the other, without needing the other
// GNU declarations.
void *memmem(const void *haystack, size_t haystackLength, const void *needle, size_t needleLength);
char *strcasestr(const char *haystack, const char *needle);

// Give up the controlling terminal. There is no controlling terminal or tty layer, and ioctl()
// returns ENOTTY for any request it does not know, which this becomes. Defined here rather than in
// <sys/ioctl.h>, since that header lists what the system implements, and this is not implemented.
#ifndef TIOCNOTTY
#define TIOCNOTTY 0x5422
#endif

// Starts a command with posix_spawn, since there is no fork or exec. xpopen_setup() and the
// commands tools/toybox-port.py rewrites to start their command as a child use it;
// ports/toybox/portability.c describes how the name is resolved.
#include <spawn.h>
int spawn_command(pid_t *__pid, const posix_spawn_file_actions_t *__actions, char *__file,
                  char **__argv, char **__envp);
