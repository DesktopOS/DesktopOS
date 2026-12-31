/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Files, as the C library needs them
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/region.h>
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <desktop/export.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

// From <sys/epoll.h>, which only the C library's epoll calls and the watch set need.
struct epoll_event;

namespace desktop::base {

// Descriptor kinds reported to libc. kCharacter denotes a terminal; kDevice a device in /dev,
// which stat() also reports as a character device but isatty() does not take for a terminal; kFifo
// other streams; kSocket a socket. stdio and isatty use the distinction for buffering and terminal
// behavior.
enum class FileKind : uint32_t {
  kRegular,
  kDirectory,
  kCharacter,
  kSymbolic,
  kFifo,
  kSocket,
  kDevice
};

// What stat() reports.
//
// A struct rather than out parameters: the C library asks one question and every field comes from
// the same source, so adding a field should not change the call.
struct FileInformation {
  uint64_t size = 0;
  FileKind kind = FileKind::kRegular;

  // Bytes of the volume its data takes, which st_blocks reports: less than `size` for a file with
  // holes. See services/files.md#allocated-size.
  uint64_t allocated = 0;

  // The mount this belongs to. Device zero is reserved for things outside the mounted namespace,
  // such as a process's terminal streams.
  uint64_t device = 0;

  // Seconds since the epoch, or zero if the format records no times (the boot archive does not).
  // Zero means unknown, not 1970.
  uint64_t modified = 0;

  // Effective read-only status: whether a write would fail, for the owner's write bit, the format,
  // the mount or the view.
  bool readOnly = false;

  // Object identity within device, reported as st_ino.
  uint64_t inode = 0;

  // The permission bits a file system reported (07777), and whether one did: nothing describes a
  // pipe, a terminal or a socket's descriptor, and their modes are the C library's to give. See
  // services/files.md#permissions.
  uint16_t mode = 0;
  bool described = false;
};

// Free space on the volume holding a file, as statvfs() reports it.
//
// Separate from FileInformation because it describes the volume rather than the name. See
// desktop::stats::Space for what free blocks do and do not promise; in short, not writable bytes.
struct FileSpace {
  uint64_t blockSize = 0;
  uint64_t totalBlocks = 0;
  uint64_t freeBlocks = 0;
  uint64_t files = 0;
};

// How the terminal behind a descriptor reads and writes: the part of termios this system
// implements. A pseudoterminal keeps it in its pages (see <base/pseudoterminal.h>).
struct TerminalSettings {
  bool canonical = true;
  bool echo = true;
  bool signals = true;

  // ICRNL: a carriage return reaches a raw reader as a newline. Canonical mode ends a line at
  // either whatever this says.
  bool translateReturn = true;

  // OPOST and ONLCR: a newline a program writes reaches the terminal as a carriage return and a
  // newline, while both are set.
  bool processOutput = true;
  bool translateNewline = true;

  uint8_t minimum = 1;

  bool endsLines() const { return processOutput && translateNewline; }
};

struct FileOperations {
  // `mode` is the permission bits O_CREAT gives a file it makes, already masked with the umask.
  int (*open)(const char *path, int flags, uint16_t mode, int *descriptor);

  // A read-only descriptor over caller-supplied bytes, with no name.
  //
  // This is what a here-document needs. Otherwise a shell would have to write a temporary file,
  // open it and unlink it, which needs writable storage.
  int (*openMemory)(const void *bytes, size_t length, int *descriptor);

  // Like open, resolved against a directory descriptor rather than the working directory, as
  // directory walks need: toybox's dirtree walks with openat() and fstatat(), avoiding re-resolving
  // a path per level. `directory` is AT_FDCWD for the working directory.
  //
  // Unlike open(), this also opens directories: a walk opens each directory it descends into, and
  // fdopendir() reads entries from the result.
  int (*openAt)(int directory, const char *path, int flags, uint16_t mode, int *descriptor);
  int (*read)(int descriptor, void *buffer, size_t count, long *transferred);

  // Writes go through the file table rather than directly to a system call, so the three standard
  // descriptors are ordinary descriptors the program was given and can be redirected. A program
  // that installs no table falls back to the debug port (see the C library's Write sysdep).
  int (*write)(int descriptor, const void *buffer, size_t count, long *transferred);
  int (*seek)(int descriptor, int64_t offset, int whence, int64_t *position);

  // pread() and pwrite(): a read or write at `offset` that leaves the position alone, even with
  // O_APPEND. Only files, memory descriptors and memory files have offsets; the rest fail with
  // ESPIPE.
  int (*readAt)(int descriptor, void *buffer, size_t count, int64_t offset, long *transferred);
  int (*writeAt)(int descriptor, const void *buffer, size_t count, int64_t offset,
                 long *transferred);
  int (*close)(int descriptor);

  // Describes what a descriptor or path refers to. Exactly one is given; `descriptor` is negative
  // when the path is used. `follow` applies to the path's last component and is ignored for a
  // descriptor.
  int (*measure)(int descriptor, const char *path, bool follow, FileInformation *into);

  // measure() resolved against a directory descriptor: fstatat(). A walk calls it once per entry,
  // which is why a directory descriptor remembers the path it was opened with.
  int (*measureAt)(int directory, const char *path, bool follow, FileInformation *into);

  // The pages behind an open descriptor, for mmap. `pages` receives a pageset handle the caller
  // owns, and `offset` where the file starts in it.
  //
  // The handle has write access when the descriptor was opened for writing, which allows shared
  // writable mappings: the pages are the cache, so writing through one writes the file.
  int (*pages)(int descriptor, PagesetHandle *pages, uint64_t *offset, uint64_t *size);

  // Directory traversal and process-local path state. Directory entries are written as the
  // platform's struct dirent records, which is the buffer shape mlibc consumes.
  int (*openDirectory)(const char *path, int *descriptor);
  int (*readEntries)(int descriptor, void *buffer, size_t capacity, size_t *used);
  // access() and faccessat(): `directory` is AT_FDCWD, or the directory a relative path starts
  // from.
  int (*access)(int directory, const char *path, int mode);
  int (*getCwd)(char *buffer, size_t size);
  int (*chdir)(const char *path);
  int (*fchdir)(int descriptor);

  // Descriptor operations used by stdio and by zsh's movefd(). A duplicate shares the underlying
  // open-file position, as POSIX descriptors do.
  int (*duplicate)(int descriptor, int minimum, int *copy);
  int (*duplicateTo)(int descriptor, int copy);

  // A duplicate numbered past every descriptor a POSIX call can name or make, for a library that
  // holds one behind its program's back, as spawn()'s stream relays do: open(), dup(), dup2() and
  // fcntl() never land on it, so the program can neither reuse the number nor replace what it
  // names. read(), write(), poll() and close() take it as any other.
  int (*duplicateHidden)(int descriptor, int *copy);
  int (*statusFlags)(int descriptor, int *flags);

  // Sets a file's length. Exactly one is given; a negative `descriptor` means the path is used
  // (truncate() rather than ftruncate()).
  int (*resize)(int descriptor, const char *path, uint64_t length);

  // posix_fallocate(): allocates [offset, offset + length) of a regular file open for writing, and
  // grows the file to reach it, so writes there cannot fail for space. ENOSPC when the volume
  // cannot hold it, which leaves the length as it was; EFBIG past what a write could reach; ESPIPE
  // for a pipe and ENODEV for anything else that is not a regular file. See
  // services/files.md#writes-and-durability.
  int (*allocate)(int descriptor, uint64_t offset, uint64_t length);

  // Removes a name. `isDirectory` says which kind is expected, distinguishing rmdir() from
  // unlink().
  //
  // Resolved against a directory descriptor like openAt, for the same callers: `rm -r` and `find
  // -delete` unlink relative to each directory they open. `directory` is AT_FDCWD for the working
  // directory.
  int (*remove)(int directory, const char *path, bool isDirectory);

  // Creates a directory, resolved the same way, with permission bits `mode`, already masked with
  // the umask.
  int (*makeDirectory)(int directory, const char *path, uint16_t mode);

  // Renames within one directory. Moves across directories return EXDEV, which callers already
  // handle (moving between file systems returns it too) by copying and removing.
  int (*rename)(int fromDirectory, const char *from, int toDirectory, const char *to);

  // Makes `path`, resolved like the others, a symbolic link to `target`, which is stored as given.
  // EPERM for a file system with no links, as symlink() reports it.
  int (*makeLink)(const char *target, int directory, const char *path);

  // fsync: writes a file's dirty pages back and makes it durable, or a directory's names.
  int (*sync)(int descriptor);

  // Changes the times of a path resolved against `directory`, or of the descriptor itself when
  // `path` is null or empty. Only modification time is stored; `updateModified` false still
  // validates that the target exists and is writable for an access-only update.
  int (*setTimes)(int directory, const char *path, bool follow, bool updateModified,
                  uint64_t modified);

  // Sets the permission bits of a path resolved like setTimes, or of the descriptor itself, as
  // chmod and its forms do. EOPNOTSUPP for a symbolic link, whose mode is fixed; EPERM where the
  // file system's modes are fixed; EROFS where the mount or view allows no change.
  int (*setMode)(int directory, const char *path, bool follow, uint16_t mode);

  // Reports and changes the terminal mode and size for a descriptor on either end of a
  // pseudoterminal. ENOTTY for any other descriptor, which is what tcgetattr and TIOCGWINSZ report
  // for a file.
  //
  // The mode belongs to the terminal, not the descriptor: setting it affects everything reading
  // that terminal, as with any tty. Setting the size tells the slave end's readers it changed. See
  // services/terminal.md#pseudoterminals.
  int (*terminalMode)(int descriptor, TerminalSettings *mode);
  int (*setTerminalMode)(int descriptor, const TerminalSettings *mode);
  int (*windowSize)(int descriptor, uint16_t *columns, uint16_t *rows);
  int (*setWindowSize)(int descriptor, uint16_t columns, uint16_t rows);

  // Reads a symbolic link's target, resolved against a directory like the other *at operations. The
  // bytes are not terminated, and a short buffer receives a truncated target rather than an error,
  // as readlink() requires.
  int (*readLink)(int directory, const char *path, void *buffer, size_t capacity, size_t *used);

  // The event end a descriptor's readiness is reported on, with the bits in <base/readiness.h>, for
  // serving the descriptor to a child as a Stream (Stream.readinessEvent). `event` receives a new
  // handle the caller owns, with kReadinessWatchRights, or an invalid handle for a descriptor that
  // is always ready, such as a regular file. EBADF identifies a closed descriptor, and ENOSYS a
  // descriptor kind with no event end, such as an epoll descriptor.
  //
  // A handle of its own, so the caller can wait on it after releasing the descriptor table lock
  // without another thread's close() reusing what it waits on.
  int (*readinessEvent)(int descriptor, EventHandle *event);

  // Which of the process's initial streams (0, 1 or 2) a descriptor is, or -1 for a file. EBADF if
  // closed.
  //
  // This lets a shell pass a child a redirection it applied to itself. Children receive channels
  // and shared rings rather than descriptors (see services/loader/loader.capnp), so the shell must
  // know for each of its three streams whether there is a channel to pass, a pipe or terminal end
  // (ringEnd), or bytes to serve, which only the file table knows. fstat cannot tell: two
  // descriptors can both be character devices and still be different streams. A standard stream
  // this process was given as a pipe or terminal end is -1 here, since it is one like any other.
  int (*streamIndex)(int descriptor, int *stream);

  // The process a pseudoterminal's interrupts, window changes and hang-up are posted to, set on its
  // master end as base::Pseudoterminal::setSession sets it, which is what tcsetpgrp() does there.
  // ENOTTY for a descriptor that is not a master end, or else ESRCH for an invalid handle. See
  // services/terminal.md#interrupts-and-window-changes.
  int (*setTerminalSession)(int descriptor, ProcessHandle process);

  // Free space on the volume holding a path or descriptor. Exactly one is given; a negative
  // `descriptor` means the path is used. This is statvfs().
  //
  // The volume is determined from the mount table: the longest mount point covering the path wins,
  // so /Volumes/Data/x reports the Data volume rather than the system volume.
  int (*space)(int descriptor, const char *path, FileSpace *into);

  // Two descriptors over one ring: `descriptors[0]` reads and `descriptors[1]` writes.
  //
  // The ring is in pages this process creates and the ends are an event pair (see
  // <base/pipe.h>), so no service is involved, and an end given to a child (ringEnd below) is the
  // same pipe in both processes. Reading waits for data and writing to a full pipe waits for room,
  // on the event, without the descriptor table lock. See services/files.md#pipes.
  int (*pipe)(int descriptors[2]);

  // eventfd(): a 64-bit counter in this process, with EFD_NONBLOCK and EFD_SEMAPHORE (see
  // services/files.md#event-counters). EINVAL for any other flag but EFD_CLOEXEC.
  int (*counter)(unsigned int initial, int flags, int *descriptor);

  // New handles to a pipe end's or pseudoterminal end's pages and event, owned by the caller, for
  // giving the end to a child through Loader.launch's ring fields. EBADF for a closed descriptor
  // and EINVAL for one that is neither.
  int (*ringEnd)(int descriptor, PagesetHandle *pages, EventHandle *event);

  // openpty(): a new pseudoterminal, `descriptors[0]` on its master end and `descriptors[1]` on its
  // slave end, both read and write. Nothing serves it (see <base/pseudoterminal.h>).
  int (*terminal)(int descriptors[2]);

  // posix_openpt() and ptsname(): a new pseudoterminal's master end, and the name its slave end
  // opens by. The name means something only in the process that made the pseudoterminal, and only
  // until the slave end it names has been opened and every descriptor on it closed. ENOTTY from
  // terminalName for a descriptor that is not such a master end.
  int (*openTerminal)(int flags, int *descriptor);
  int (*terminalName)(int descriptor, char *buffer, size_t size);

  // A descriptor holding a kernel handle, which it takes whether or not this succeeds: the
  // DesktopOS form of an object descriptor such as Linux's dma-buf. It cannot be read, written or
  // seeked, unless it is a memory file (makeMemoryFile); fstat reports a regular file whose inode
  // identifies the handle, shared by its duplicates, empty unless the handle is a pageset. One
  // holding an event end is watched on that end by poll() and epoll, as a GPU sync file is
  // (<gpu/native.h>); any other has no readiness. Closing the last one closes the handle.
  //
  // `rights` must be those the handle has: readHandle duplicates with them and reports them.
  int (*wrapHandle)(Handle handle, HandleRights rights, int *descriptor);

  // A new handle to what a descriptor holds, with its rights, owned by the caller. EBADF if the
  // descriptor holds no handle.
  int (*readHandle)(int descriptor, Handle *duplicate, HandleRights *rights);

  // BSD sockets, one entry per C library call: socket(), socketpair(), bind(), connect(),
  // listen(), accept4(), sendmsg(), recvmsg(), shutdown(), getsockname() or getpeername() (`peer`
  // says which), getsockopt() and setsockopt(). Results are errno values; ENOTSOCK for a
  // descriptor that is not a socket. read() and write() on a socket are recv() and send() with no
  // flags. Network sockets go to the network service (see services/network.md#sockets); AF_UNIX
  // ones are channels between programs (see services/local-sockets.md), and only they come in
  // pairs.
  //
  // Blocking calls wait without the table lock, so other threads' descriptors stay usable.
  int (*socket)(int family, int type, int protocol, int *descriptor);
  int (*socketPair)(int family, int type, int protocol, int descriptors[2]);
  int (*bind)(int descriptor, const struct sockaddr *address, socklen_t length);
  int (*connect)(int descriptor, const struct sockaddr *address, socklen_t length);
  int (*listen)(int descriptor, int backlog);
  int (*accept)(int descriptor, int flags, struct sockaddr *address, socklen_t *length,
                int *accepted);
  int (*sendMessage)(int descriptor, const struct msghdr *message, int flags, ssize_t *sent);
  int (*receiveMessage)(int descriptor, struct msghdr *message, int flags, ssize_t *received);
  int (*shutdown)(int descriptor, int how);
  int (*socketName)(int descriptor, bool peer, struct sockaddr *address, socklen_t capacity,
                    socklen_t *length);
  int (*getSocketOption)(int descriptor, int level, int name, void *value, socklen_t *length);
  int (*setSocketOption)(int descriptor, int level, int name, const void *value, socklen_t length);

  // fcntl(F_SETFL). Only O_NONBLOCK on a socket, local socket, pipe end or stream changes anything;
  // other descriptors and flags are accepted and ignored.
  int (*setStatusFlags)(int descriptor, int flags);

  // fcntl's record locks: F_SETLK, or F_SETLKW with `wait`, and F_GETLK, which fills `request` in.
  // A lock belongs to the process, and closing its last descriptor on a file releases what it held
  // there. Only regular files are locked. See services/files.md#byte-range-locks.
  int (*lock)(int descriptor, struct flock *request, bool wait);
  int (*testLock)(int descriptor, struct flock *request);

  // flock(): `operation` is LOCK_SH, LOCK_EX or LOCK_UN, with LOCK_NB not to wait. The lock covers
  // the whole file and belongs to the open file description, so duplicates share it and closing
  // the last of them releases it. It and the process's fcntl() locks on the file are different
  // owners and conflict. EAGAIN when LOCK_NB finds another in the way; EINVAL for anything but a
  // regular file. See services/files.md#whole-file-locks.
  int (*lockDescription)(int descriptor, int operation);

  // FIONREAD: the bytes a read would return without waiting. ENOTTY for a descriptor that cannot
  // say.
  int (*readableBytes)(int descriptor, int *bytes);

  // Name resolution through the network service, for getaddrinfo(), gethostbyname() and
  // getnameinfo(). Each call has its own connection and waits without the table lock, since a
  // lookup can take seconds. Results are zero or an EAI_ value. See
  // services/network.md#name-resolution.
  //
  // resolveName passes each address of `family` (AF_INET, AF_INET6 or AF_UNSPEC for both) to
  // `found`, in the order to try them, and writes the name they belong to after any aliases to
  // `canonical`, truncated to fit. EAI_NONAME when the name does not exist or has no such address.
  int (*resolveName)(const char *name, int family,
                     void (*found)(void *context, int family, const uint8_t *address),
                     void *context, char *canonical, size_t capacity);

  // The name an address's reverse record gives. `address` is four bytes for AF_INET and sixteen
  // for AF_INET6. EAI_OVERFLOW when the name does not fit in `capacity` with its terminator.
  int (*resolveAddress)(int family, const uint8_t *address, char *name, size_t capacity);

  // Whether an interface has an IPv4 address, or an IPv6 address that is not link-local, other
  // than loopback's: what AI_ADDRCONFIG asks. An errno value.
  int (*addressesConfigured)(bool *ipv4, bool *ipv6);

  // Passes each address of each interface to `found`, in the network service's order, for
  // getifaddrs(): the interface's name, whether its link is up, whether it is the loopback
  // interface, AF_INET or AF_INET6, the address (four or sixteen bytes) and its prefix length. An
  // errno value.
  int (*interfaceAddresses)(void (*found)(void *context, const char *name, bool up, bool loopback,
                                          int family, const uint8_t *address, uint8_t prefixLength),
                            void *context);

  // Passes each interface's name and index to `found`, in the network service's order, for
  // if_nametoindex(), if_indextoname() and if_nameindex(). An errno value.
  int (*interfaces)(void (*found)(void *context, const char *name, unsigned index), void *context);

  // The page the Time service publishes the system's time zone and locale in, mapped read-only for
  // as long as the program runs, for local time when TZ is not set and setlocale() when LANG is
  // not. Asks the service the first time and hands back the same page after that. An errno value:
  // EAGAIN when the service could not be reached. See services/time.md.
  int (*systemRegion)(const PublishedRegion **page);

  // What poll() and epoll bind to a port for a descriptor: its readiness event, or an epoll
  // descriptor's port, observe-only, which is readable while it has packets queued. readinessOf in
  // <base/readiness.h> reads either's signals. Otherwise as readinessEvent: a new handle the caller
  // owns, invalid for a descriptor that is always ready.
  int (*readinessSource)(int descriptor, Handle *source);

  // epoll_create1(), epoll_ctl() and epoll_wait(): a watch set, a descriptor whose registrations
  // stay bound between waits. Results are errno values. `deadline` is as for portWait (see
  // <base/system/port.h>), and `count` receives the number of events written. See
  // services/files.md#watch-sets.
  int (*watchSetCreate)(int *descriptor);
  int (*watchSetControl)(int set, int operation, int descriptor, const struct epoll_event *event);
  int (*watchSetWait)(int set, struct epoll_event *events, int capacity, uint64_t deadline,
                      int *count);

  // RLIMIT_NOFILE: one more than the highest descriptor number the table will hand out, and the
  // ceiling that can be raised to. Setting takes both; raising the ceiling is EPERM, a soft limit
  // above it EINVAL. Descriptors already open above a lowered limit stay open. See
  // library/README.md#the-c-library.
  int (*descriptorLimits)(uint64_t *soft, uint64_t *hard);
  int (*setDescriptorLimits)(uint64_t soft, uint64_t hard);

  // sync(): writes every volume in the namespace to its device. EIO if any failed.
  int (*syncAll)();

  // fdraft() and fexchange() (<sys/exchange.h>): a file no directory names beside the one a
  // descriptor open for writing has, opened for reading and writing as `copy`; and what two such
  // descriptors' files hold, swapped. EXDEV for files on two volumes, EOPNOTSUPP where the file
  // system cannot. See services/files.md#safe-saves.
  int (*draft)(int descriptor, int *copy);
  int (*exchange)(int descriptor, int other);

  // fclone() (<sys/exchange.h>): the file `descriptor` has open for writing made to hold what
  // `from`'s does, sharing its blocks. EXDEV for files on two volumes and EOPNOTSUPP where the file
  // system cannot, for which the caller copies instead. See services/files.md#clones.
  int (*clone)(int descriptor, int from);

  // copy_file_range(): up to `length` bytes of the file `from` has open copied into the one `into`
  // has open for writing, by the file system rather than through this process. An offset that is
  // null is the descriptor's position, which moves by what was copied. EXDEV and EOPNOTSUPP as for
  // clone. See services/files.md#copying-within-a-file-system.
  int (*copyRange)(int from, const uint64_t *fromOffset, int into, const uint64_t *intoOffset,
                   uint64_t length, uint64_t *copied);

  // memfd_create(): a descriptor on a new, empty memory file, a handle descriptor (wrapHandle)
  // whose pageset holds the bytes and which reads, writes, seeks and changes length as a regular
  // file does. Without `sealable` it can take no seals. See services/files.md#memory-files.
  int (*makeMemoryFile)(bool sealable, int *descriptor);

  // fcntl(F_ADD_SEALS) when `adding` is nonzero, and F_GET_SEALS: a memory file's seals after
  // adding them. EINVAL for any other descriptor; EPERM once F_SEAL_SEAL is set.
  int (*seal)(int descriptor, int adding, int *seals);
};

// Installs the operations; whatever provides files does this once before use. Null uninstalls.
Export void setFileOperations(const FileOperations *operations);

// The installed operations, or null in a program linking no file library.
Export const FileOperations *fileOperations();

// Writes to this program's output, storing the number of bytes written through `written` if given
// (possibly short). Correctly interleaved with printf, since both use the same C library stream.
//
// Goes through the C library rather than the system call, so the error is the C library's errno,
// expressed as a SystemCallError like everywhere else.
//
// Inline because it is only a wrapper: the C library call is already the exported symbol.
inline SystemCallError write(const void *buffer, size_t length, size_t *written = nullptr) {
  auto count = ::write(STDOUT_FILENO, buffer, length);

  // The C library reports failure as -1 with errno set; this returns the error directly so callers
  // test one value. The cast is defined even for an errno the enumeration does not name.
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
