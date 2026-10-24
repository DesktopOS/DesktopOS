// Target configuration for libcurl and the curl tool, in place of the curl_config.h upstream's
// configure or CMake would write. Both architectures are little-endian LP64 with mlibc's ansi,
// posix, elf and lsb options; a facility is enabled only where the system backs it, since a
// declared function can still be a missing sysdep that aborts. See README.md.
#pragma once

#if defined(__aarch64__)
#define CURL_OS "aarch64-desktop-desktopos"
#else
#define CURL_OS "x86_64-desktop-desktopos"
#endif

// Protocols: HTTP and HTTPS (with WebSockets), FILE, and the plain-text ones that need nothing the
// system lacks. LDAP needs a library; SMB and NTLM need MD4, which OpenSSL keeps in its legacy
// provider; RTSP, MQTT and IPFS gateways are left out until something needs them.
#define CURL_DISABLE_LDAP 1
#define CURL_DISABLE_LDAPS 1
#define CURL_DISABLE_RTSP 1
#define CURL_DISABLE_MQTT 1
#define CURL_DISABLE_IPFS 1
#define CURL_DISABLE_KERBEROS_AUTH 1
#define CURL_DISABLE_NEGOTIATE_AUTH 1

// TLS through the system's OpenSSL, trusting what the rest of the system trusts.
#define USE_OPENSSL 1
#define CURL_CA_BUNDLE "/Desktop/Data/ssl/cert.pem"
#define HAVE_SSL_SET0_WBIO 1

// The system zlib, brotli and zstd, for compressed transfers.
#define HAVE_LIBZ 1
#define HAVE_BROTLI 1
#define HAVE_ZSTD 1

// Name resolution on a thread per lookup, so a lookup can time out; getaddrinfo asks the network
// service, which is safe from any thread.
#define USE_RESOLV_THREADED 1
#define HAVE_THREADS_POSIX 1
#define HAVE_GETADDRINFO 1
#define HAVE_GETADDRINFO_THREADSAFE 1
#define HAVE_FREEADDRINFO 1

#define USE_IPV6 1
#define HAVE_SOCKADDR_IN6_SIN6_SCOPE_ID 1
#define HAVE_STRUCT_SOCKADDR_STORAGE 1
#define HAVE_SA_FAMILY_T 1

// Sockets. Unix-domain sockets are the C library's local sockets (services/local-sockets.md),
// for --unix-socket; --abstract-unix-socket fails, since abstract names are refused. curl prefers
// a pipe to socketpair for its wakeups, and the pipe stays in this process.
#define USE_UNIX_SOCKETS 1
#define HAVE_SYS_UN_H 1
#define HAVE_SOCKETPAIR 1
#define HAVE_SOCKET 1
#define HAVE_RECV 1
#define HAVE_SEND 1
#define HAVE_SENDMSG 1
#define HAVE_GETPEERNAME 1
#define HAVE_GETSOCKNAME 1
#define HAVE_FCNTL 1
#define HAVE_FCNTL_O_NONBLOCK 1
#define HAVE_POLL 1
#define HAVE_PIPE 1
#define HAVE_PIPE2 1
#define HAVE_ARPA_INET_H 1
#define HAVE_NETDB_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_NETINET_TCP_H 1
#define HAVE_NETINET_UDP_H 1
#define HAVE_NET_IF_H 1
#define HAVE_POLL_H 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_SYS_SOCKET_H 1
#define HAVE_SYS_IOCTL_H 1

// Headers.
#define HAVE_DIRENT_H 1
#define HAVE_FCNTL_H 1
#define HAVE_LIBGEN_H 1
#define HAVE_LOCALE_H 1
#define HAVE_STDATOMIC_H 1
#define HAVE_STDBOOL_H 1
#define HAVE_STRINGS_H 1
#define HAVE_SYS_PARAM_H 1
#define HAVE_SYS_RESOURCE_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_TERMIOS_H 1
#define HAVE_UNISTD_H 1
#define HAVE_UTIME_H 1

// Functions and types.
#define HAVE_ATOMIC 1
#define HAVE_BASENAME 1
#define HAVE_BOOL_T 1
#define HAVE_CLOCK_GETTIME_MONOTONIC 1
#define HAVE_FNMATCH 1
#define HAVE_FSEEKO 1
#define HAVE_DECL_FSEEKO 1
#define HAVE_GETEUID 1
#define HAVE_GETPPID 1
#define HAVE_GETHOSTNAME 1
#define HAVE_GETTIMEOFDAY 1
#define HAVE_GMTIME_R 1
#define HAVE_LOCALTIME_R 1
#define HAVE_OPENDIR 1
#define HAVE_POSIX_STRERROR_R 1
#define HAVE_STRERROR_R 1
#define HAVE_REALPATH 1
#define HAVE_SCHED_YIELD 1
#define HAVE_SETLOCALE 1
#define HAVE_SIGACTION 1
#define HAVE_SIGNAL 1
#define HAVE_STRCASECMP 1
#define HAVE_STRUCT_TIMEVAL 1
#define HAVE_SUSECONDS_T 1
#define HAVE_UTIMES 1
#define HAVE_WRITABLE_ARGV 1

// libcurl exports only its API, which upstream marks CURL_EXTERN.
#define CURL_HIDDEN_SYMBOLS 1
#define CURL_EXTERN_SYMBOL __attribute__((__visibility__("default")))

#define SIZEOF_INT 4
#define SIZEOF_LONG 8
#define SIZEOF_LONG_LONG 8
#define SIZEOF_OFF_T 8
#define SIZEOF_CURL_OFF_T 8
#define SIZEOF_CURL_SOCKET_T 4
#define SIZEOF_SIZE_T 8
#define SIZEOF_TIME_T 8
