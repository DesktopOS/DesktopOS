/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Waiting for files to change
 *   toybox port
 **********************************************************/
#pragma once

// What portability.c's xnotify functions, which `tail -f` follows files with, are built on: a set
// of absolute paths, each followed with Directory.watch through vfs::PathWatch (watch.cpp). A file
// is reported changed when its directory reports its name, which for a write is once its pages are
// written back (services/files.md#watching-directories).
#ifdef __cplusplus
extern "C" {
#endif

struct file_watch;

// An empty set, or null with errno set.
struct file_watch *file_watch_create(void);

// Follows `path`, which is absolute, returning its index in the set, counting from zero, or -1 with
// errno set. A path is reported once as soon as following it begins, so a change made between
// reading the file and adding it is not missed.
int file_watch_add(struct file_watch *watch, const char *path);

// Waits until a path in the set may have changed, and returns its index. A path changed several
// times since it was last returned is returned once.
int file_watch_wait(struct file_watch *watch);

#ifdef __cplusplus
}
#endif
