/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Files, as the C library needs them
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <desktop/export.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// What a descriptor can do, as a table of function pointers rather than as calls.
//
// Because of where the two halves live. The C library's system dependencies are in libbase, which
// is below the RPC stack: reaching a file system means a Cap'n Proto client running on an executor,
// and both of those are linked above this. So whichever library provides files installs itself
// here, and a program that links none leaves the table empty and gets the ENOSYS it always had.
// It is the arrangement `__desktop_processVmar` already uses for the same shape.
//
// Errno values rather than SystemCallError, because every caller is a system dependency and that is
// what one returns. Zero is success.
//
// Nothing here is a system call. A file is a pageset, so open() maps it and read() is a memcpy out
// of that mapping -- see services/files.md.
// What a name turns out to be. A console is here because the C library asks: stdio calls fstat on
// every stream it opens to decide how to buffer it, and the three descriptors a program starts with
// are not files.
enum class FileKind : uint32_t { kRegular, kDirectory, kCharacter };

struct FileOperations {
  int (*open)(const char *path, int flags, int *descriptor);
  int (*read)(int descriptor, void *buffer, size_t count, long *transferred);

  // Writing comes through here now, where it used to go straight to a system call with the console
  // compiled into it. That is what makes the three descriptors a program starts with things it was
  // given rather than numbers the kernel recognises, and so what makes them redirectable. A program
  // that installs no table falls back to the debug port -- see the C library's Write sysdep.
  int (*write)(int descriptor, const void *buffer, size_t count, long *transferred);
  int (*seek)(int descriptor, int64_t offset, int whence, int64_t *position);
  int (*close)(int descriptor);

  // How long what a descriptor or a path names is, and what kind of thing it is. Exactly one of the
  // two is given; `descriptor` is negative when the path is what to look at.
  int (*measure)(int descriptor, const char *path, uint64_t *size, FileKind *kind);

  // The pages behind an open descriptor, for mmap. `pages` receives a pageset handle the caller
  // owns and `offset` where in it the file begins.
  int (*pages)(int descriptor, PagesetHandle *pages, uint64_t *offset, uint64_t *size);

  // Directory traversal and process-local path state. Directory entries are written as the
  // platform's struct dirent records, which is the buffer shape mlibc consumes.
  int (*openDirectory)(const char *path, int *descriptor);
  int (*readEntries)(int descriptor, void *buffer, size_t capacity, size_t *used);
  int (*access)(const char *path, int mode);
  int (*getCwd)(char *buffer, size_t size);
  int (*chdir)(const char *path);

  // Descriptor operations used by stdio and by zsh's movefd(). A duplicate shares the underlying
  // open-file position, as POSIX descriptors do.
  int (*duplicate)(int descriptor, int minimum, int *copy);
  int (*duplicateTo)(int descriptor, int copy);
  int (*statusFlags)(int descriptor, int *flags);
};

// Installs them, which whatever provides files does once before anything can ask. Null uninstalls,
// which nothing has a reason to do.
Export void setFileOperations(const FileOperations *operations);

// What is installed, or null in a program that links no file library.
Export const FileOperations *fileOperations();
} // namespace desktop::base
