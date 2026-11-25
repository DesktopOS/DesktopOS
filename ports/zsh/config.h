#pragma once

// A deliberately conservative zsh configuration. mlibc exposes more POSIX symbols than the
// DesktopOS sysdep implements, so link tests would overstate what the shell can actually use.
#define CACHE_USERNAMES 0
// The line editor works on characters rather than bytes: the C library is UTF-8, and zsh takes
// widths from its wcwidth(), which the Terminal also lays out by. See library/text.md.
#define CONFIG_LOCALE 1
#define DEFAULT_HISTSIZE 30
#define DEFAULT_FCEDIT "vi"
#define DEFAULT_PATH "/Desktop/Apps"
#define DEFAULT_READNULLCMD "cat"
#define DEFAULT_TMPPREFIX "/tmp/zsh"
#define DL_EXT ""
#define GETPGRP_VOID 1
#define HAVE_ALLOCA 1
#define HAVE_CLOCK_GETTIME 1
#define HAVE_DIFFTIME 1
#define HAVE_DIRENT_H 1
#define HAVE_ERRNO_H 1
#define HAVE_FCNTL_H 1
#define HAVE_FSEEKO 1
#define HAVE_FSTAT 1
#define HAVE_FTELLO 1
#define HAVE_GETCWD 1
#define HAVE_GETENV 1
#define HAVE_GETHOSTNAME 1
#define HAVE_GETLOGIN 1
// The C library's one-user database (library/base/mlibc/users.cpp): USERNAME is its name, and
// ~user and user-name completion find it.
#define HAVE_GETPWENT 1
#define HAVE_GETPWNAM 1
#define HAVE_GETPWUID 1
#define HAVE_PWD_H 1
// And its group database, which zsh/parameter's $usergroups reads.
#define HAVE_GETGRGID 1
#define HAVE_GETGRNAM 1
#define HAVE_GRP_H 1
#define HAVE_GETRUSAGE 1
// Src/jobs.c uses MAXRSS_IN_KB wherever it has getrusage() but defines it only with this, which
// Linux's configure always sets. The member exists; getrusage() leaves it 0, so TIMEFMT's %M
// prints 0 and REPORTMEMORY reports nothing.
#define HAVE_STRUCT_RUSAGE_RU_MAXRSS 1
#define HAVE_GETTIMEOFDAY 1
#define HAVE_INTTYPES_H 1
#define HAVE_IOCTL_PROTO 1
#define HAVE_ISBLANK 1
#define HAVE_ISINF 1
#define HAVE_ISNAN 1
#define HAVE_ISWBLANK 1
#define HAVE_LANGINFO_H 1
#define HAVE_LIMITS_H 1
#define HAVE_LOCALE_H 1
#define HAVE_LSTAT 1
#define HAVE_MEMCPY 1
#define HAVE_MEMMOVE 1
#define HAVE_MKTIME 1
// zsh makes its temporary files, such as the one fc and r edit, with mkstemp(). Without it, it
// names them with mktemp(), which the C library does not have.
#define HAVE_MKSTEMP 1
#define HAVE_MMAP 1
#define HAVE_MUNMAP 1
#define HAVE_NL_LANGINFO 1
// The line editor waits for the rest of a key sequence, and each byte of a bracketed paste, with
// poll(), and `read -t` with select(), which the C library builds on poll(). Without them zsh
// waits through termios VMIN and VTIME, which the Terminal does not enforce, and leaves the
// terminal in a mode the line editor never asked for. zsh also counts redraw cost only with
// select(). See services/files.md#readiness-and-poll.
#define HAVE_POLL 1
#define HAVE_POLL_H 1
#define HAVE_SELECT 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_PUTENV 1
// Symbolic links resolve (services/files.md#symbolic-links), so the :A and :P modifiers, cd -P,
// pwd -P and CHASE_LINKS follow them. Without these zsh replaces readlink() with one that fails.
#define HAVE_READLINK 1
#define HAVE_REALPATH 1
#define HAVE_SETENV 1
#define HAVE_SETPGID 1
// Setting the user and group IDs succeeds for the one user's own (library/base/mlibc/sysdeps.cpp),
// so unsetting PRIVILEGED, as a script restoring every option does, drops nothing and carries on.
#define HAVE_SETEGID 1
#define HAVE_SETEUID 1
#define HAVE_SETLOCALE 1
#define HAVE_SETGID 1
#define HAVE_SETUID 1
#define HAVE_SETREGID 1
#define HAVE_SETREUID 1
#define HAVE_STDARG_H 1
#define HAVE_STDDEF_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRERROR 1
#define HAVE_STRFTIME 1
// zsh/datetime's `strftime -r`, over the C library's own strptime(), which leaves the fields the
// input does not name as they were, as zsh_system.h asks with _STRPTIME_DONTZERO.
#define HAVE_STRPTIME 1
#define HAVE_STRINGS_H 1
#define HAVE_STRING_H 1
#define HAVE_STRSTR 1
#define HAVE_STRTOUL 1
#define HAVE_STRUCT_DIRENT_D_INO 1
#define HAVE_STRUCT_TIMESPEC 1
#define HAVE_STRUCT_TIMEZONE 1
#define HAVE_SYS_RESOURCE_H 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_SYS_MMAN_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_TIMES_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_UTSNAME_H 1
#define HAVE_SYS_WAIT_H 1
#define HAVE_TCGETPGRP 1
#define HAVE_TCGETATTR 1
#define HAVE_TCSETPGRP 1
#define HAVE_TERMIOS_H 1
#define HAVE_UNISTD_H 1
#define HAVE_UNAME 1
#define HAVE_UNSETENV 1
// Children are started with posix_spawn's machinery and collected with waitpid(), which reports
// those this shell stopped and resumed, so the job table and job control are upstream's. See
// README.md#jobs.
#define HAVE_WAITPID 1
#define JOB_CONTROL 1
#define HAVE_UNION_INIT 1
#define HAVE_VARIABLE_LENGTH_ARRAYS 1
#define HAVE_WCHAR_H 1
#define HAVE_WCTOMB 1
#define IOCTL_IN_SYS_IOCTL 1
#define LONG_IS_64_BIT 1
#define MACHTYPE "desktop"
#define MAX_FUNCTION_DEPTH 500
#define MULTIBYTE_SUPPORT 1
#define OSTYPE "desktopos"
#define RESTRICTED_R 1
#define STDC_HEADERS 1
#define TGETENT_SUCCESS 1
#define TGOTO_PROTO_MISSING 1
#define USE_LSEEK 1
#define VENDOR "desktop"
