// Target configuration for OpenSSH, in place of the config.h upstream's configure would write.
// Both architectures are little-endian LP64 with mlibc's ansi, posix, linux, glibc, elf and lsb
// options. It began as configure's output against the SDK, then lost what the system does not back,
// since configure only links when cross-compiling and a declared function can still be a missing
// sysdep that fails or aborts. See README.md.
#pragma once

// Paths: configuration in the system volume, keys and known hosts in the user's home directory
// (the user database's /Home), and programs where the Loader finds them.
#define SSHDIR "/Desktop/Data/ssh"
#define _PATH_SSH_PROGRAM "/Desktop/Tools/ssh"
#define _PATH_SFTP_SERVER "/Desktop/Tools/sftp-server"
#define _PATH_SSH_ASKPASS_DEFAULT "/Desktop/Apps/ssh-askpass"
#define _PATH_BSHELL "/Desktop/Tools/zsh"
#define _PATH_STDPATH "/Desktop/Tools:/Desktop/Apps"
#define _PATH_PRIVSEP_CHROOT_DIR "/Desktop/Data/ssh/empty"
#define SSH_PRIVSEP_USER "user"

// ssh is started on pipes, by posix_spawn in scp and sftp (tools/openssh-port.py). A socketpair
// would gain nothing: a spawned child's standard streams are relayed by a thread in this process
// whatever descriptor they come from (library/base-cpp/spawn.cpp).
#define USE_PIPES 1

// Left out: login records (utmp, wtmp, lastlog and btmp), PKCS#11 and FIDO security keys (which
// load providers with dlopen and reach USB devices through middleware the system lacks), and what
// fork, file locks and passing standard streams would back: ssh-agent's start in the background,
// connection multiplexing and ssh -f. Their callers report the failure at run time.

// Platform behavior configure detected.
#define BROKEN_CLOSEFROM 1
#define BROKEN_ONE_BYTE_DIRENT_D_NAME 1
#define BROKEN_STRNVIS 1
#define DISABLE_LASTLOG 1
#define DISABLE_UTMP 1
#define DISABLE_UTMPX 1
#define DISABLE_WTMP 1
#define DISABLE_WTMPX 1
#define GETPGRP_VOID 1
#define PLEDGE_EXTRA_INET
#define GLOB_HAS_ALTDIRFUNC 1
#define LINK_OPNOTSUPP_ERRNO EPERM
#define SANDBOX_NULL 1
#define SNPRINTF_CONST const
#define VARIABLE_DECLARATION_AFTER_CODE 1
#define VARIABLE_LENGTH_ARRAYS 1

// OpenSSL and zlib.
#define HAVE_BN_IS_PRIME_EX 1
#define HAVE_EC_KEY_METHOD_NEW 1
#define HAVE_EC_POINT_GET_AFFINE_COORDINATES 1
#define HAVE_EC_POINT_GET_AFFINE_COORDINATES_GFP 1
#define HAVE_EC_POINT_SET_AFFINE_COORDINATES 1
#define HAVE_EC_POINT_SET_AFFINE_COORDINATES_GFP 1
#define HAVE_EVP_CHACHA20 1
#define HAVE_EVP_CIPHER_CTX_GET_UPDATED_IV 1
#define HAVE_EVP_CIPHER_CTX_IV 1
#define HAVE_EVP_CIPHER_CTX_IV_NOCONST 1
#define HAVE_EVP_DIGESTFINAL_EX 1
#define HAVE_EVP_DIGESTINIT_EX 1
#define HAVE_EVP_DIGESTSIGN 1
#define HAVE_EVP_DIGESTVERIFY 1
#define HAVE_EVP_MD_CTX_COPY_EX 1
#define HAVE_EVP_PKEY_GET_RAW_PRIVATE_KEY 1
#define HAVE_EVP_PKEY_GET_RAW_PUBLIC_KEY 1
#define HAVE_EVP_SHA256 1
#define HAVE_EVP_SHA384 1
#define HAVE_EVP_SHA512 1
#define HAVE_LIBZ 1
#define HAVE_OPENSSL_VERSION 1
#define HAVE_OPENSSL_VERSION_NUM 1
#define HAVE_RSA_GENERATE_KEY_EX 1
#define HAVE_RSA_GET_DEFAULT_METHOD 1
#define OPENSSL_HAS_ED25519 1
#define OPENSSL_PRNG_ONLY 1
#define USE_BRAINPOOLP256R1 1
#define WITH_OPENSSL 1
#define WITH_ZLIB 1

// Headers.
#define HAVE_DIRENT_H 1
#define HAVE_ELF_H 1
#define HAVE_ENDIAN_H 1
#define HAVE_FCNTL_H 1
#define HAVE_FNMATCH_H 1
#define HAVE_GLOB_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_LANGINFO_H 1
#define HAVE_LIBGEN_H 1
#define HAVE_LIMITS_H 1
#define HAVE_LOCALE_H 1
#define HAVE_NETDB_H 1
#define HAVE_POLL_H 1
#define HAVE_PTY_H 1
#define HAVE_STDDEF_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRINGS_H 1
#define HAVE_STRING_H 1
#define HAVE_SYS_FILE_H 1
#define HAVE_SYS_MMAN_H 1
#define HAVE_SYS_PARAM_H 1
#define HAVE_SYS_POLL_H 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_SYS_STATVFS_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_SYSMACROS_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_UN_H 1
#define HAVE_TIME_H 1
#define HAVE_UNISTD_H 1
#define HAVE_UTIME_H 1
#define HAVE_WCHAR_H 1

// Declarations.
#define HAVE_DECL_AI_NUMERICSERV 1
#define HAVE_DECL_BZERO 1
#define HAVE_DECL_FTRUNCATE 1
#define HAVE_DECL_GETENTROPY 1
#define HAVE_DECL_GETPEEREID 0
#define HAVE_DECL_GLOB_NOMATCH 1
#define HAVE_DECL_HOWMANY 1
#define HAVE_DECL_HTOBE32 1
#define HAVE_DECL_HTOLE64 1
#define HAVE_DECL_H_ERRNO 1
#define HAVE_DECL_INFINITY 1
#define HAVE_DECL_LE32TOH 1
#define HAVE_DECL_LE64TOH 1
#define HAVE_DECL_MAXSYMLINKS 1
#define HAVE_DECL_MEMMEM 1
#define HAVE_DECL_NFDBITS 1
#define HAVE_DECL_OFFSETOF 1
#define HAVE_DECL_O_NONBLOCK 1
#define HAVE_DECL_READV 1
#define HAVE_DECL_SHUT_RD 1
#define HAVE_DECL_UINT32_MAX 1
#define HAVE_DECL_WRITEV 1
#define HAVE_DECL__GETLONG 0
#define HAVE_DECL__GETSHORT 0

// Types and sizes.
#define HAVE_CLOCK_T 1
#define HAVE_FD_MASK 1
#define HAVE_FSBLKCNT_T 1
#define HAVE_FSFILCNT_T 1
#define HAVE_INT64_T 1
#define HAVE_INTMAX_T 1
#define HAVE_INTXX_T 1
#define HAVE_IN_ADDR_T 1
#define HAVE_IN_PORT_T 1
#define HAVE_LONG_DOUBLE 1
#define HAVE_LONG_LONG 1
#define HAVE_MODE_T 1
#define HAVE_NFDS_T 1
#define HAVE_PID_T 1
#define HAVE_RLIMIT_NPROC /**/
#define HAVE_SA_FAMILY_T 1
#define HAVE_SIG_ATOMIC_T 1
#define HAVE_SIZE_T 1
#define HAVE_SSIZE_T 1
#define HAVE_SS_FAMILY_IN_SS 1
#define HAVE_STRUCT_ADDRINFO 1
#define HAVE_STRUCT_DIRENT_D_TYPE 1
#define HAVE_STRUCT_IN6_ADDR 1
#define HAVE_STRUCT_PASSWD_PW_GECOS 1
#define HAVE_STRUCT_POLLFD_FD 1
#define HAVE_STRUCT_SOCKADDR_IN6 1
#define HAVE_STRUCT_SOCKADDR_IN6_SIN6_SCOPE_ID 1
#define HAVE_STRUCT_SOCKADDR_STORAGE 1
#define HAVE_STRUCT_STAT_ST_BLKSIZE 1
#define HAVE_STRUCT_STAT_ST_MTIM 1
#define HAVE_STRUCT_STAT_ST_MTIME 1
#define HAVE_STRUCT_TIMESPEC 1
#define HAVE_STRUCT_TIMEVAL 1
#define HAVE_UINTMAX_T 1
#define HAVE_UINTXX_T 1
#define HAVE_UNSIGNED_LONG_LONG 1
#define HAVE_U_CHAR 1
#define HAVE_U_INT 1
#define HAVE_U_INT64_T 1
#define HAVE_U_INTXX_T 1
#define SIZEOF_INT 4
#define SIZEOF_LONG_INT 8
#define SIZEOF_LONG_LONG_INT 8
#define SIZEOF_SHORT_INT 2
#define SIZEOF_TIME_T 8

// Functions the C library backs.
#define HAVE_ASPRINTF 1
#define HAVE_ATTRIBUTE__NONNULL__ 1
#define HAVE_ATTRIBUTE__NONSTRING__ 1
#define HAVE_BASENAME 1
#define HAVE_BCOPY 1
#define HAVE_BZERO 1
#define HAVE_CALLOC 1
#define HAVE_CLOCK 1
#define HAVE_CLOCK_GETTIME 1
#define HAVE_CONST_GAI_STRERROR_PROTO 1
#define HAVE_DIRFD 1
#define HAVE_DIRNAME 1
#define HAVE_ENDGRENT 1
#define HAVE_FCHMOD 1
#define HAVE_FCHMODAT 1
#define HAVE_FCHOWN 1
#define HAVE_FCHOWNAT 1
#define HAVE_FNMATCH 1
#define HAVE_FREEADDRINFO 1
#define HAVE_FSTATAT 1
#define HAVE_FSTATVFS 1
#define HAVE_FUTIMES 1
#define HAVE_GAI_STRERROR 1
#define HAVE_GETADDRINFO 1
#define HAVE_GETCWD 1
#define HAVE_GETENTROPY 1
#define HAVE_GETLINE 1
#define HAVE_GETNAMEINFO 1
#define HAVE_GETOPT 1
#define HAVE_GETPAGESIZE 1
#define HAVE_GETPGID 1
#define HAVE_GETPGRP 1
#define HAVE_GETRLIMIT 1
#define HAVE_GETSID 1
#define HAVE_GETTIMEOFDAY 1
#define HAVE_GLOB 1
#define HAVE_INET_ATON 1
#define HAVE_INET_NTOA 1
#define HAVE_INET_NTOP 1
#define HAVE_ISBLANK 1
#define HAVE_KILLPG 1
#define HAVE_LLABS 1
#define HAVE_LOCALTIME_R 1
#define HAVE_MALLOC 1
#define HAVE_MBLEN 1
#define HAVE_MBTOWC 1
#define HAVE_MEMMEM 1
#define HAVE_MEMMOVE 1
#define HAVE_MKDTEMP 1
#define HAVE_MMAP 1
#define HAVE_NANOSLEEP 1
#define HAVE_NL_LANGINFO 1
#define HAVE_OPENPTY 1
#define HAVE_POLL 1
#define HAVE_PPOLL 1
#define HAVE_PSELECT 1
#define HAVE_RAISE 1
#define HAVE_REALLOC 1
#define HAVE_REALLOCARRAY 1
#define HAVE_REALPATH 1
#define HAVE_SETEGID 1
#define HAVE_SETENV 1
#define HAVE_SETEUID 1
#define HAVE_SETLINEBUF 1
#define HAVE_SETREGID 1
#define HAVE_SETRESGID 1
#define HAVE_SETRESUID 1
#define HAVE_SETREUID 1
#define HAVE_SETRLIMIT 1
#define HAVE_SETSID 1
#define HAVE_SETVBUF 1
#define HAVE_SIGACTION 1
#define HAVE_SNPRINTF 1
#define HAVE_STATVFS 1
#define HAVE_STRCASESTR 1
#define HAVE_STRDUP 1
#define HAVE_STRERROR 1
#define HAVE_STRFTIME 1
#define HAVE_STRLCAT 1
#define HAVE_STRLCPY 1
#define HAVE_STRNDUP 1
#define HAVE_STRNLEN 1
#define HAVE_STRPTIME 1
#define HAVE_STRSEP 1
#define HAVE_STRSIGNAL 1
#define HAVE_STRTOLL 1
#define HAVE_STRTOUL 1
#define HAVE_STRTOULL 1
#define HAVE_SYSCONF 1
#define HAVE_TCGETPGRP 1
#define HAVE_TCSENDBREAK 1
#define HAVE_TIME 1
#define HAVE_TIMEGM 1
#define HAVE_TRUNCATE 1
#define HAVE_UNLINKAT 1
#define HAVE_UNSETENV 1
#define HAVE_USLEEP 1
#define HAVE_UTIMENSAT 1
#define HAVE_UTIMES 1
#define HAVE_VASPRINTF 1
#define HAVE_VA_COPY 1
#define HAVE_VSNPRINTF 1
#define HAVE_WAITPID 1
#define HAVE_WCWIDTH 1
#define HAVE___FUNCTION__ 1
#define HAVE___PROGNAME 1
#define HAVE___VA_COPY 1
#define HAVE___func__ 1
