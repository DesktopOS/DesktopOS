/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
#define PREFIX "/Desktop/Apps"
#define EXEC_PREFIX "/Desktop/Apps"
#define VPATH ""
#define PY_SUPPORT_TIER 0

// VERSION is not here. apps/meson.build reads it out of upstream's Include/patchlevel.h and
// passes it, because the standard library is named after it too and one of the two would
// otherwise be left behind by a submodule bump. SOABI is not here for the same shape of reason:
// it names the architecture, and the extension modules on the volume are named after it.

// Where a library would be under the prefix, which nothing here reads: Modules/getpath.c insists
// the macro exist and uses it to build the candidate paths it searches, and ports/python/main.c
// sets module_search_paths outright so that search never runs.
#define PLATLIBDIR "lib"

// The name of the macOS framework this was built as, which is none.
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

// The x87 control word is a thing only x86 has. aarch64 rounds through FPCR, which CPython does
// not reach for; nothing replaces this entry there.
#if defined(__x86_64__)
#define HAVE_GCC_ASM_FOR_X87 1
#define HAVE_GCC_ASM_FOR_X64 1
#endif

/* ---- Headers ----------------------------------------------------------------------------- */
//
// Each of these was compiled against the target include path. A header being present says only
// that its declarations exist; whether the call behind one works is the section after this.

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
#define HAVE_SYS_UTSNAME_H 1
#define HAVE_SYS_WAIT_H 1
#define HAVE_TERMIOS_H 1
#define HAVE_UNISTD_H 1
#define HAVE_UTIME_H 1
#define HAVE_WCHAR_H 1

/* ---- Files ------------------------------------------------------------------------------- */
//
// services/files.md is the system this rests on. A file is a pageset, a descriptor table lives in
// library/base-cpp/files.cpp, and /Desktop is sealed read-only while /Home and /Volumes are not.

#define HAVE_DUP 1
#define HAVE_DUP2 1
#define HAVE_FACCESSAT 1
#define HAVE_FCHMOD 1
#define HAVE_FCHMODAT 1
#define HAVE_FDOPENDIR 1
#define HAVE_FSTATAT 1
#define HAVE_FSTATVFS 1
#define HAVE_FSYNC 1
#define HAVE_FTRUNCATE 1
#define HAVE_FUTIMENS 1
#define HAVE_LSTAT 1
#define HAVE_MKDIRAT 1
#define HAVE_OPENAT 1
#define HAVE_READLINK 1
#define HAVE_READLINKAT 1
#define HAVE_READV 1
#define HAVE_REALPATH 1
#define HAVE_RENAMEAT 1
#define HAVE_STATVFS 1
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

// mmap is real on both counts: anonymous pages come from the kernel zeroed, and a file-backed
// mapping is vmarMap of the file's own pageset. See the VmMap sysdep.
#define HAVE_MMAP 1

// Readiness, both spellings. poll() walks the descriptor table asking each file whether it is
// ready; select() is the Pselect sysdep, which converts the bitmaps and then calls that same loop.
// The header macros above are not these: without HAVE_POLL, selectmodule.c compiles without
// select.poll at all, which is the one of the two that costs nothing to answer.
#define HAVE_POLL 1
#define HAVE_SELECT 1

// Two descriptors over a buffer in this process, waited on with the descriptor table's lock let
// go -- see services/files.md. pipe2() takes O_CLOEXEC and ignores it, because nothing here execs;
// it refuses O_NONBLOCK, because F_SETFL cannot deliver it either.
#define HAVE_PIPE 1
#define HAVE_PIPE2 1

// Only a child this process started, and only by its own id: there is no process tree here to
// walk and no group to wait on, so -1 is not answerable. That is what subprocess asks for.
#define HAVE_WAITPID 1

/* ---- Time -------------------------------------------------------------------------------- */
//
// Two clocks, CLOCK_REALTIME and CLOCK_MONOTONIC. nanosleep is a futex wait and never returns
// EINTR, so time.sleep() runs to completion whatever a handler does.

#define HAVE_CLOCK 1
#define HAVE_CLOCK_GETTIME 1
#define HAVE_MKTIME 1
#define HAVE_NANOSLEEP 1
#define HAVE_STRFTIME 1
#define HAVE_TIMEGM 1
#define HAVE_TIMES 1
#define HAVE_WCSFTIME 1

/* ---- Threads ----------------------------------------------------------------------------- */
//
// Real pthreads over real kernel futexes -- library/base/mlibc/thread.cpp -- so the GIL and
// threading work rather than being emulated. 2 MiB stacks with a guard page.

#define WITH_THREAD 1

/* ---- Signals ----------------------------------------------------------------------------- */
//
// user-include/base/signal.h is the whole of it: sigaction records a disposition and exactly two
// signals are ever delivered, SIGWINCH and SIGINT, synchronously out of a blocking terminal read
// before it returns EINTR. That is the shape PyErr_CheckSignals is written for, so Ctrl-C at the
// prompt raises KeyboardInterrupt -- and nothing else about signals is true here.

#define HAVE_SIGACTION 1
#define HAVE_STRSIGNAL 1
#define HAVE_SIGINFO_T_SI_BAND 1

/* ---- Process identity -------------------------------------------------------------------- */
//
// Identity, not creation. There is no fork and no exec; a process is built by the Loader out of
// an image and a set of channels -- services/loader/loader.capnp.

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

#define HAVE_GETHOSTNAME 1
#define HAVE_SYSCONF 1
#define HAVE_UNAME 1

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
//
// The one that decides whether the interpreter starts at all: Python/bootstrap_hash.c has to seed
// the hash randomisation before anything else and gives up if it cannot. getentropy is real here,
// over the entropy device -- library/base-cpp/entropy.cpp and drivers/virtioentropy.

#define HAVE_GETENTROPY 1

/* ---- How this interpreter is built ------------------------------------------------------- */

#define WITH_PYMALLOC 1

// Extension modules that are not in the interpreter are objects on the volume beside it, opened by
// Python/dynload_shlib.c over this system's dlopen -- which takes the path the importer found, not
// a soname; see library/loader.md. HAVE_DYNAMIC_LOADING is what gives _imp create_dynamic() and
// importlib its ExtensionFileLoader. ports/python/modules.list says which modules are which.
//
// Not a shared libpython: the interpreter is one image and exports its API out of that image, which
// is what an opened module binds against. apps/meson.build passes SOABI, and the file names on the
// volume are built from the same string.

#define HAVE_DYNAMIC_LOADING 1
#define HAVE_DLOPEN 1
#define HAVE_DLFCN_H 1

// Both are asked with #if rather than #ifdef, and pycore_import.h picks the interpreter's default
// dlopen flags off the first: RTLD_NOW, which is what binding is here whatever is asked for.
#define HAVE_DECL_RTLD_NOW 1
#define HAVE_DECL_RTLD_LAZY 1

/* ---- Deliberately absent ----------------------------------------------------------------- */
// Disabled facilities include fork/exec, general signal delivery, networking,
// ptys and APIs without working DesktopOS sysdeps. Declarations in mlibc
// headers do not establish runtime support. See ports/python/README.md and
// library/base/mlibc/include/mlibc/sysdeps.hpp before enabling another HAVE_* macro.
// waitpid supports known children; dl_iterate_phdr exists for unwinding even though
// this CPython configuration does not enable its use.
