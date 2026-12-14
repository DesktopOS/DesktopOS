/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What CPython is allowed to assume about this system
 *   Python port
 **********************************************************/
#pragma once

// Explicit target configuration. Header or link probes cannot detect missing DesktopOS
// sysdeps, and some declared mlibc operations trap when called. Enable HAVE_* only after
// checking its implementation. See ports/python/README.md for supported facilities.
// Sizes and alignments below use the LP64, little-endian target ABI on both architectures.

/* ---- Identity ---------------------------------------------------------------------------- */

#define PLATFORM "desktopos"
#define MULTIARCH ""
#define ABIFLAGS ""
#define PREFIX "/usr"
#define EXEC_PREFIX "/usr"
#define VPATH ""
#define PY_SUPPORT_TIER 0

// VERSION is not here. apps/meson.build reads it from upstream's Include/patchlevel.h and passes
// it, because the standard library is named after it too and a hand-written copy would fall behind
// on a submodule bump. SOABI is passed the same way: it names the architecture, and the extension
// modules on the volume are named after it.

// The library directory under the prefix, which nothing reads: Modules/getpath.c requires the macro
// to build its candidate paths, and ports/python/main.c sets module_search_paths so that search
// never runs.
#define PLATLIBDIR "lib"

// The macOS framework name, which is none.
#define _PYTHONFRAMEWORK ""

// The seven-bit-clean subset, which is all a hand-written config should claim.
#define STDC_HEADERS 1
#define HAVE_PROTOTYPES 1

/* ---- The machine ------------------------------------------------------------------------- */

#define SIZEOF_SHORT 2
#define SIZEOF_INT 4
#define SIZEOF_LONG 8
#define SIZEOF_LONG_LONG 8
#define SIZEOF_VOID_P 8
#define SIZEOF_SIZE_T 8
#define SIZEOF_PID_T 4
#define SIZEOF_OFF_T 8
#define SIZEOF_TIME_T 8
#define SIZEOF_WCHAR_T 4
#define SIZEOF_FLOAT 4
#define SIZEOF_DOUBLE 8
#define SIZEOF_LONG_DOUBLE 16
#define SIZEOF__BOOL 1
#define SIZEOF_UINTPTR_T 8
#define SIZEOF_FPOS_T 8
#define SIZEOF_PTHREAD_T 8
#define SIZEOF_PTHREAD_KEY_T 8

#define ALIGNOF_LONG 8
#define ALIGNOF_SIZE_T 8
#define ALIGNOF_MAX_ALIGN_T 16

// Both architectures are little-endian, so WORDS_BIGENDIAN and the two big-endian double
// spellings stay undefined.
#define DOUBLE_IS_LITTLE_ENDIAN_IEEE754 1

#define HAVE_LONG_DOUBLE 1
#define HAVE_GCC_UINT128_T 1
#define HAVE_STD_ATOMIC 1
#define HAVE_BUILTIN_ATOMIC 1
#define HAVE_COMPUTED_GOTOS 1
#define HAVE_SSIZE_T 1
#define HAVE_USABLE_WCHAR_T 1

// The x87 control word exists only on x86. aarch64 rounds through FPCR, which CPython does not use,
// so nothing replaces this entry there.
#if defined(__x86_64__)
#define HAVE_GCC_ASM_FOR_X87 1
#define HAVE_GCC_ASM_FOR_X64 1
#endif

/* ---- Headers ----------------------------------------------------------------------------- */
// Each of these was compiled against the target include path. A header being present means only
// that its declarations exist; whether the calls work is the next section's concern.

#define HAVE_ALLOCA_H 1
#define HAVE_DIRENT_H 1
#define HAVE_ERRNO_H 1
#define HAVE_FCNTL_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_LANGINFO_H 1
#define HAVE_POLL_H 1
#define HAVE_PTHREAD_H 1
#define HAVE_SCHED_H 1
#define HAVE_SIGNAL_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STRINGS_H 1
#define HAVE_SYS_EPOLL_H 1
#define HAVE_SYS_FILE_H 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_SYS_MMAN_H 1
#define HAVE_SYS_PARAM_H 1
#define HAVE_SYS_POLL_H 1
#define HAVE_SYS_RESOURCE_H 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_STATVFS_H 1
#define HAVE_SYS_TIMES_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_UIO_H 1
#define HAVE_SYS_UN_H 1
#define HAVE_SYS_UTSNAME_H 1
#define HAVE_SYS_WAIT_H 1
#define HAVE_TERMIOS_H 1
#define HAVE_UNISTD_H 1
#define HAVE_UTIME_H 1
#define HAVE_WCHAR_H 1

/* ---- Files ------------------------------------------------------------------------------- */
// See services/files.md. A file is a pageset, the descriptor table lives in
// library/base-cpp/files.cpp, and /Desktop is read-only while /Home and /Volumes are writable.

#define HAVE_DUP 1
#define HAVE_DUP2 1
#define HAVE_FACCESSAT 1
#define HAVE_FCHMOD 1
#define HAVE_FCHMODAT 1
#define HAVE_FDOPENDIR 1
// Whole-file locks belonging to the descriptor (services/files.md#whole-file-locks), so
// fcntl.flock calls flock() rather than emulating it with record locks, which belong to the
// process.
#define HAVE_FLOCK 1
#define HAVE_FSTATAT 1
#define HAVE_FSTATVFS 1
#define HAVE_FSYNC 1
#define HAVE_FTRUNCATE 1
// File.allocate, as a write reaching the range would ask; see
// services/files.md#writes-and-durability.
#define HAVE_POSIX_FALLOCATE 1
#define HAVE_FUTIMENS 1
#define HAVE_LSTAT 1
#define HAVE_MKDIRAT 1
#define HAVE_OPENAT 1
// At an offset, leaving the position alone: FileOperations readAt and writeAt, for files and
// memory descriptors. See services/files.md.
#define HAVE_PREAD 1
#define HAVE_PWRITE 1
#define HAVE_READLINK 1
#define HAVE_READLINKAT 1
#define HAVE_READV 1
#define HAVE_REALPATH 1
#define HAVE_RENAMEAT 1
#define HAVE_STATVFS 1
#define HAVE_SYMLINK 1
#define HAVE_SYMLINKAT 1
#define HAVE_TRUNCATE 1
#define HAVE_UNLINKAT 1
#define HAVE_UTIMENSAT 1
#define HAVE_WRITEV 1

#define HAVE_DIRENT_D_TYPE 1
#define HAVE_DIRFD 1
#define HAVE_STAT_TV_NSEC 1
#define HAVE_STRUCT_STAT_ST_BLKSIZE 1
#define HAVE_STRUCT_STAT_ST_BLOCKS 1
#define HAVE_STRUCT_STAT_ST_RDEV 1

#define HAVE_FSEEKO 1
#define HAVE_FTELLO 1
#define HAVE_GETC_UNLOCKED 1
#define HAVE_SETVBUF 1

// mmap works for both kinds: anonymous pages come from the kernel zeroed, and a file-backed mapping
// is vmarMap of the file's pageset. See the VmMap sysdep.
#define HAVE_MMAP 1

// A memory file is a pageset in the descriptor table; see services/files.md#memory-files.
#define HAVE_MEMFD_CREATE 1

// Readiness, all three forms. poll() asks each file in the descriptor table whether it is ready;
// select() is the Pselect sysdep, which converts the bitmaps and calls the same loop. These differ
// from the header macros above: without HAVE_POLL, selectmodule.c omits select.poll. select.epoll
// is a watch set (services/files.md#watch-sets), and selectors.DefaultSelector picks it, as on
// Linux.
#define HAVE_POLL 1
#define HAVE_SELECT 1
#define HAVE_EPOLL 1
#define HAVE_EPOLL_CREATE1 1

// Two descriptors over a buffer in this process, waited on with the descriptor table's lock
// released; see services/files.md. pipe2() accepts and ignores O_CLOEXEC, since nothing execs, and
// O_NONBLOCK, like F_SETFL, makes an end fail with EAGAIN rather than wait.
#define HAVE_PIPE 1
#define HAVE_PIPE2 1

// openpty() from the port's <pty.h>, over the descriptor table's pseudoterminals; see
// services/terminal.md#pseudoterminals. There is no forkpty(), so pty.fork() and pty.spawn() fail.
#define HAVE_OPENPTY 1
#define HAVE_PTY_H 1

// Only a child this process started, and only by its id: there is no process tree or process group,
// so -1 is not supported. That is what subprocess uses.
#define HAVE_WAITPID 1

/* ---- Sockets ----------------------------------------------------------------------------- */
// TCP and UDP over IPv4 and IPv6 through the network service; see services/network.md#sockets.
// Names resolve through the service's resolver with getaddrinfo and getnameinfo, and gethostbyname
// is built on the same lookup. AF_UNIX sockets and socketpair are channels the C library makes
// (services/local-sockets.md), so socket.socketpair, which asyncio wakes its loop with, needs no
// network service. getservbyname and getprotobyname read /etc/services and /etc/protocols
// (services/files.md#settings-files), and gethostbyaddr is mlibc's stub.

#define HAVE_SYS_SOCKET_H 1
#define HAVE_NETDB_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_NETINET_TCP_H 1
#define HAVE_ARPA_INET_H 1
#define ENABLE_IPV6 1
#define HAVE_ADDRINFO 1
#define HAVE_SOCKADDR_STORAGE 1
#define HAVE_SOCKET 1
#define HAVE_SOCKETPAIR 1
#define HAVE_ACCEPT 1
#define HAVE_ACCEPT4 1
#define HAVE_BIND 1
#define HAVE_CONNECT 1
#define HAVE_LISTEN 1
#define HAVE_SHUTDOWN 1
#define HAVE_GETPEERNAME 1
#define HAVE_GETSOCKNAME 1
#define HAVE_RECVFROM 1
#define HAVE_SENDTO 1
#define HAVE_SETSOCKOPT 1
#define HAVE_GETADDRINFO 1
#define HAVE_GETNAMEINFO 1
#define HAVE_GAI_STRERROR 1
#define HAVE_GETHOSTBYNAME 1
#define HAVE_INET_ATON 1
#define HAVE_INET_NTOA 1
#define HAVE_INET_PTON 1

/* ---- Libraries --------------------------------------------------------------------------- */
// The system's zlib, zstd, OpenSSL and SQLite, which the zlib, _zstd, _ssl, _hashlib and _sqlite3
// modules link; see ports/zlib/README.md, ports/zstd/README.md, ports/openssl/README.md and
// ports/sqlite/README.md. SQLite is built
// with sqlite3_serialize, as it is by default; loading SQLite extensions from Python is left off,
// as upstream's configure leaves it.

#define HAVE_ZLIB_COPY 1
#define PY_SQLITE_HAVE_SERIALIZE 1

/* ---- Time -------------------------------------------------------------------------------- */
//
// Two clocks, CLOCK_REALTIME and CLOCK_MONOTONIC. nanosleep is a futex wait and never returns
// EINTR, so time.sleep() runs to completion whatever a handler does.
//
// clock(), times() and getrusage() report processor time from the kernel's accounting, all of it
// as user time; so do CLOCK_PROCESS_CPUTIME_ID and CLOCK_THREAD_CPUTIME_ID, behind
// time.process_time() and time.thread_time().
//
// Local time is the C library's (services/time.md): localtime fills struct tm's tm_zone and
// tm_gmtoff, and tzset rereads TZ. HAVE_DECL_TZNAME stays off, so the time module works out
// timezone, altzone and tzname from localtime in January and July rather than from the globals.

#define HAVE_CLOCK 1
#define HAVE_CLOCK_GETTIME 1
#define HAVE_MKTIME 1
#define HAVE_NANOSLEEP 1
#define HAVE_STRFTIME 1
#define HAVE_STRUCT_TM_TM_ZONE 1
#define HAVE_TIMEGM 1
#define HAVE_TIMES 1
#define HAVE_TM_ZONE 1
#define HAVE_WCSFTIME 1
#define HAVE_WORKING_TZSET 1

/* ---- Threads ----------------------------------------------------------------------------- */
// pthreads over kernel futexes (library/base/mlibc/thread.cpp), so the GIL and threading work
// natively. 2 MB stacks with a guard page.

#define WITH_THREAD 1

/* ---- Signals ----------------------------------------------------------------------------- */
// See user-include/base/signal.h. SIGINT, SIGTERM, SIGHUP and SIGWINCH handlers run at blocking
// calls, which then fail with EINTR, and on the C library's attention thread, which main.c starts
// so a loop running bytecode hears of them too; PyErr_CheckSignals then raises KeyboardInterrupt
// or runs the Python handler. The mask is per thread, kill() reaches this process and its
// children, and sigwait takes a held signal. Other signals are only ever raised by the program.

#define HAVE_SIGACTION 1
#define HAVE_STRSIGNAL 1
#define HAVE_SIGINFO_T_SI_BAND 1
#define HAVE_KILL 1
#define HAVE_PAUSE 1
#define HAVE_PTHREAD_SIGMASK 1
#define HAVE_SIGPENDING 1
#define HAVE_SIGWAIT 1

/* ---- Process identity -------------------------------------------------------------------- */
// Identity only. There is no fork or exec; the Loader builds a process from an image and a set of
// channels (services/loader/loader.capnp).

#define HAVE_GETEGID 1
#define HAVE_GETEUID 1
#define HAVE_GETGID 1
#define HAVE_GETLOGIN 1
#define HAVE_GETPGID 1
#define HAVE_GETPGRP 1
#define HAVE_GETPID 1
#define HAVE_GETPPID 1
#define HAVE_GETRUSAGE 1
#define HAVE_GETUID 1
#define HAVE_SETPGID 1
#define HAVE_UMASK 1

// Niceness over the scheduler's five levels, reaching this process and the children it started;
// see kernel/scheduling.md#from-user-space.
#define HAVE_GETPRIORITY 1
#define HAVE_NICE 1
#define HAVE_SETPRIORITY 1

#define HAVE_GETHOSTNAME 1
#define HAVE_SYSCONF 1
#define HAVE_UNAME 1

/* ---- Users ------------------------------------------------------------------------------- */
// One user and one group, ID 1000, from the database built into the C library
// (library/base/mlibc/users.cpp): pwd and grp read it through mlibc's parsers.

#define HAVE_GETPWENT 1
#define HAVE_GETPWNAM_R 1
#define HAVE_GETPWUID_R 1
#define HAVE_GETGRGID_R 1
#define HAVE_GETGRNAM_R 1
#define HAVE_STRUCT_PASSWD_PW_GECOS 1
#define HAVE_STRUCT_PASSWD_PW_PASSWD 1

/* ---- Terminal ---------------------------------------------------------------------------- */
//
// ICANON, ECHO and ISIG are implemented. VMIN round-trips but is not enforced.
// ioctl supports TIOCGWINSZ, TIOCGPGRP and TIOCSPGRP. See services/terminal.md.

#define HAVE_TCGETPGRP 1
#define HAVE_TCSETPGRP 1
#define HAVE_TTYNAME_R 1

/* ---- Text -------------------------------------------------------------------------------- */

#define HAVE_SETLOCALE 1
#define HAVE_MBRTOWC 1
#define HAVE_WCSCOLL 1
#define HAVE_WCSXFRM 1
#define HAVE_WMEMCMP 1
#define HAVE_SNPRINTF 1
#define HAVE_STRLCPY 1

/* ---- Maths ------------------------------------------------------------------------------- */

#define HAVE_ACOSH 1
#define HAVE_ASINH 1
#define HAVE_ATANH 1
#define HAVE_ERF 1
#define HAVE_ERFC 1
#define HAVE_EXPM1 1
#define HAVE_LOG1P 1
#define HAVE_LOG2 1

/* ---- Randomness -------------------------------------------------------------------------- */
// Required for the interpreter to start: Python/bootstrap_hash.c seeds hash randomization first and
// fails if it cannot. getentropy uses the kernel's generator (kernel/random.md).

#define HAVE_GETENTROPY 1

/* ---- How this interpreter is built ------------------------------------------------------- */

#define WITH_PYMALLOC 1

// Extension modules outside the interpreter are objects on the volume beside it, opened by
// Python/dynload_shlib.c through this system's dlopen, which takes the path the importer found
// rather than a soname; see library/loader.md. HAVE_DYNAMIC_LOADING provides _imp.create_dynamic()
// and importlib's ExtensionFileLoader. ports/python/modules.list says which modules are built in.
//
// There is no shared libpython: the interpreter is one image and exports its API, which opened
// modules bind against. apps/meson.build passes SOABI, and the file names on the volume use the
// same string.

#define HAVE_DYNAMIC_LOADING 1
#define HAVE_DLOPEN 1
#define HAVE_DLFCN_H 1

// Both are tested with #if rather than #ifdef, and pycore_import.h takes the default dlopen flags
// from the first: RTLD_NOW, which is how binding always works here.
#define HAVE_DECL_RTLD_NOW 1
#define HAVE_DECL_RTLD_LAZY 1

/* ---- Deliberately absent ----------------------------------------------------------------- */
// Disabled facilities include fork/exec, forkpty, signals from outside this process's own
// family and APIs without working DesktopOS sysdeps. Declarations in mlibc
// headers do not establish runtime support. See ports/python/README.md and
// library/base/mlibc/include/mlibc/sysdeps.hpp before enabling another HAVE_* macro.
// waitpid supports known children; dl_iterate_phdr exists for unwinding even though
// this CPython configuration does not enable its use.
