/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Files, as the C library needs them
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <desktop/export.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

namespace desktop::base {

// What a descriptor can do, as a table of function pointers rather than as calls.
//
// Because of where the two halves live. The C library's system dependencies are in libbase, which
// is below the RPC stack: reaching a file system means a Cap'n Proto client running on an executor,
// and both of those are above this. So libbase-cpp installs itself here before a program's own
// code runs, and a program linked against libbase alone leaves the table empty and gets ENOSYS.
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
// kCharacter is a terminal. kFifo is the other kind of stream -- a pipe, or a stream a test or a
// shell is holding the far end of -- and the two are separated because isatty() is the question
// programs ask to decide whether anybody is watching.
enum class FileKind : uint32_t { kRegular, kDirectory, kCharacter, kSymbolic, kFifo };

// What stat() reports, which is more than a length now that the file systems carry times.
//
// A struct rather than a list of out parameters: the C library asks one question -- what is this --
// and every field of the answer comes from the same place, so adding one should not change the
// shape of the call.
struct FileInformation {
  uint64_t size = 0;
  FileKind kind = FileKind::kRegular;

  // The mount this belongs to. Device zero is reserved for things outside the mounted namespace,
  // such as a process's console streams.
  uint64_t device = 0;

  // Seconds since the epoch, and **zero when the format records none** -- the boot archive keeps
  // no times. Zero is not 1970; a caller that means to print a date should treat it as unknown.
  uint64_t modified = 0;

  // Whether the format says this may not be written, which reaches the mode bits stat() reports and
  // is what a write to it is refused for. A file on a read-only mount is not marked by this: what
  // the mount allows and what the file says are separate questions.
  bool readOnly = false;

  // What stat() reports as st_ino, and the answer to "are these two names the same thing" when
  // paired with device. Unique within a volume; zero means the format does not number what it
  // holds.
  uint64_t inode = 0;
};

// How much room the volume holding a file has, as statvfs() reports it.
//
// Separate from FileInformation because the two answer about different things: one is about a name
// and the other about the volume that name is on. The comments on desktop::stats::Space say what
// free blocks does and does not promise, and the short version is that it is not bytes a caller can
// write.
struct FileSpace {
  uint64_t blockSize = 0;
  uint64_t totalBlocks = 0;
  uint64_t freeBlocks = 0;
  uint64_t files = 0;
};

// How the terminal behind a descriptor is reading, which is the part of termios this system
// implements. It is services/console/console.capnp's TerminalMode said again here, because the C
// library's system dependencies are below the RPC stack and cannot see that one.
struct TerminalSettings {
  bool canonical = true;
  bool echo = true;
  bool signals = true;
  uint8_t minimum = 1;
};

struct FileOperations {
  int (*open)(const char *path, int flags, int *descriptor);

  // A read-only descriptor over bytes the caller supplies, with no name anywhere.
  //
  // What a here-document is: a run of bytes a program reads once. A shell would otherwise have to
  // write them to a temporary file, open it and unlink it -- which needs somewhere writable to put
  // it, and needs a removed file to stay readable, which Directory.remove says it does not.
  int (*openMemory)(const void *bytes, size_t length, int *descriptor);

  // The same, resolved against a descriptor rather than against the working directory, which is
  // what a directory walk needs: openat() and fstatat() are how toybox's dirtree walks a tree, and
  // how anything that recurses avoids re-resolving a path per level. `directory` is AT_FDCWD for
  // the working directory.
  //
  // Unlike open(), this answers for a directory as well as a file. A walk opens the directories it
  // descends into, and the descriptor it gets back is the one fdopendir() then reads entries from.
  int (*openAt)(int directory, const char *path, int flags, int *descriptor);
  int (*read)(int descriptor, void *buffer, size_t count, long *transferred);

  // Writing comes through here now, where it used to go straight to a system call with the console
  // compiled into it. That is what makes the three descriptors a program starts with things it was
  // given rather than numbers the kernel recognises, and so what makes them redirectable. A program
  // that installs no table falls back to the debug port -- see the C library's Write sysdep.
  int (*write)(int descriptor, const void *buffer, size_t count, long *transferred);
  int (*seek)(int descriptor, int64_t offset, int whence, int64_t *position);
  int (*close)(int descriptor);

  // What a descriptor or a path names. Exactly one of the two is given; `descriptor` is negative
  // when the path is what to look at. `follow` applies to the path's last component and is ignored
  // for a descriptor, which has already been opened.
  int (*measure)(int descriptor, const char *path, bool follow, FileInformation *into);

  // measure(), resolved against a descriptor. This is fstatat(), which a walk calls once per entry
  // and is the reason a directory descriptor has to remember the path it was opened as.
  int (*measureAt)(int directory, const char *path, bool follow, FileInformation *into);

  // The pages behind an open descriptor, for mmap. `pages` receives a pageset handle the caller
  // owns and `offset` where in it the file begins.
  //
  // The handle carries write when the descriptor was opened for writing, which is what makes a
  // shared writable mapping possible: the pages are the cache, so a write through one is a write to
  // the file.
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

  // Changing what is there, which is phase 9 of services/files.md. Appended rather than placed
  // among the others, so that the designated initialiser that fills this in keeps naming the same
  // things -- a positional insert would silently move every slot after it.

  // Sets a file's length. Exactly one of the two is given; `descriptor` is negative when the path
  // is what to change, which is truncate() rather than ftruncate().
  int (*resize)(int descriptor, const char *path, uint64_t length);

  // Takes a name out. `isDirectory` says which of the two things a name may be is expected, which
  // is the difference between rmdir() and unlink().
  //
  // Resolved against a descriptor, as openAt is and for the same callers: a walk that deletes what
  // it finds -- `rm -r`, `find -delete` -- opens each directory and unlinks relative to it rather
  // than rebuilding a path per entry. `directory` is AT_FDCWD for the working directory.
  int (*remove)(int directory, const char *path, bool isDirectory);

  // Makes one, resolved the same way.
  int (*makeDirectory)(int directory, const char *path);

  // Renames within one directory. EXDEV for a move across directories, which callers already have
  // to handle: it is what a move between file systems answers with, and copying and removing is
  // what they do about it.
  int (*rename)(int fromDirectory, const char *from, int toDirectory, const char *to);

  // Writes out everything written through a descriptor's pages that has not reached its volume.
  // Nothing else pushes them out -- the kernel declines to reclaim a dirty page rather than writing
  // it -- so this is "now" rather than "at all".
  int (*sync)(int descriptor);

  // Changes the times of a path resolved against `directory`, or of the descriptor itself when
  // `path` is null or empty. Only modification time is stored; `updateModified` false still
  // validates that the target exists and is writable for an access-only update.
  int (*setTimes)(int directory, const char *path, bool follow, bool updateModified,
                  uint64_t modified);

  // What the terminal behind a descriptor is doing, and how big it is. ENOTTY for a descriptor
  // that is not one, which is what tcgetattr and TIOCGWINSZ answer for a file.
  //
  // The mode belongs to the terminal rather than to the descriptor: setting it sets it for
  // everything reading that terminal, which is what a tty has always done. See
  // services/terminal.md.
  int (*terminalMode)(int descriptor, TerminalSettings *mode);
  int (*setTerminalMode)(int descriptor, const TerminalSettings *mode);
  int (*windowSize)(int descriptor, uint16_t *columns, uint16_t *rows);

  // Reads the text a symbolic link holds, resolved against a directory as the other *at
  // operations are. The bytes are not terminated, and a short buffer receives a truncated target
  // rather than an error, as readlink() requires.
  int (*readLink)(int directory, const char *path, void *buffer, size_t capacity, size_t *used);

  // Whether I/O on a descriptor can complete without waiting. Regular files are always ready;
  // streams ask the service behind them. EBADF identifies a closed descriptor, and ENOSYS a
  // descriptor kind for which readiness has no useful meaning yet.
  int (*readiness)(int descriptor, bool *readable, bool *writable);

  // Which of the streams the process was built holding a descriptor is -- 0, 1 or 2 -- or -1 for
  // one that is a file. EBADF for one that is closed.
  //
  // This is what lets a shell hand a child the redirection it has just applied to itself. A child
  // is given channels rather than descriptors (see services/loader/loader.capnp), so the shell has
  // to know, of each of its own three, whether there is a channel to pass on or bytes to serve --
  // and only the file table knows. fstat cannot answer it: two descriptors are both character
  // devices and are still two different streams.
  int (*streamIndex)(int descriptor, int *stream);

  // Gives the terminal an event channel for the external command or pipeline currently in front
  // of it, and takes it back before the shell resumes reading. `controller` is consumed whether
  // the operation succeeds or fails. ENOTTY when `descriptor` is not a terminal.
  int (*claimTerminalForeground)(int descriptor, ChannelHandle controller);
  int (*releaseTerminalForeground)(int descriptor);

  // How much room the volume holding a path has, or the one behind a descriptor. Exactly one of the
  // two is given; `descriptor` is negative when the path is what to look at. This is statvfs().
  //
  // Which volume a path is on is a question only the mount table answers, so this walks it rather
  // than asking the file: a path is matched against every mount point and the longest one that
  // covers it wins, which is what makes /Volumes/Data/x report the Data volume rather than the
  // system one.
  //
  // Appended, like everything above it since this table was first written, for the reason the note
  // in the middle of it gives.
  int (*space)(int descriptor, const char *path, FileSpace *into);

  // Two descriptors over one buffer: `descriptors[0]` is read and `descriptors[1]` is written.
  //
  // The buffer is in this process rather than in a service. Both ends begin here, so a round trip
  // to something else would be this process asking itself a question, carried by the executor the
  // caller is already inside. Handing an end to a child is the separate question, and the answer
  // is the one ports/zsh/launcher.cpp already gives for a redirected file: serve a Stream over the
  // descriptor.
  //
  // Reading one waits for bytes and writing a full one waits for room, which is the first thing
  // here that waits on another thread rather than on a service. See services/files.md on why that
  // waiting happens with the descriptor table's lock let go.
  int (*pipe)(int descriptors[2]);
};

// Installs them, which whatever provides files does once before anything can ask. Null uninstalls,
// which nothing has a reason to do.
Export void setFileOperations(const FileOperations *operations);

// What is installed, or null in a program that links no file library.
Export const FileOperations *fileOperations();

// Writes to this program's output. The number of bytes written is stored through `written` when one
// is given, and can be short. Interleaved correctly with printf: both go through the same C library
// stream.
//
// Over the C library rather than over the system call, so the error is the C library's errno rather
// than one the kernel chose; SystemCallError is what it is spelled as either way, which is the
// point of a program seeing one convention.
//
// Inline because that is all it is: the C library call is already the exported symbol, and a
// definition in the base library would be a second one that exists only to reach it.
inline SystemCallError write(const void *buffer, size_t length, size_t *written = nullptr) {
  auto count = ::write(STDOUT_FILENO, buffer, length);

  // The C library reports failure as -1 with errno set; this interface returns the error itself, so
  // that a caller has one value to test rather than two. The cast is well defined for an errno this
  // enumeration does not name, and such a value reaching here would mean the C library failed in a
  // way the kernel underneath it cannot.
  if (count < 0) {
    return static_cast<SystemCallError>(errno);
  }

  if (written) {
    *written = static_cast<size_t>(count);
  }

  return SystemCallError::kSuccess;
}

// Writes a null terminated string, not including the terminator.
inline SystemCallError write(const char *text, size_t *written = nullptr) {
  return write(text, strlen(text), written);
}
} // namespace desktop::base
