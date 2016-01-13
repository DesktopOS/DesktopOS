#if !defined _FEATURES_H && !defined __need_uClibc_config_h
# error Never include <bits/uClibc_config.h> directly; use <features.h> instead
#endif

#define __UCLIBC_MAJOR__ 0
#define __UCLIBC_MINOR__ 9
#define __UCLIBC_SUBLEVEL__ 33
/* Automatically generated make config: don't edit */
/* Version: 0.9.33.2 */
/* Wed Nov 28 23:00:10 2012 */
#undef __TARGET_alpha__
#undef __TARGET_arm__
#undef __TARGET_avr32__
#undef __TARGET_bfin__
#undef __TARGET_c6x__
#undef __TARGET_cris__
#undef __TARGET_e1__
#undef __TARGET_frv__
#undef __TARGET_h8300__
#undef __TARGET_hppa__
#define __TARGET_i386__ 1
#undef __TARGET_i960__
#undef __TARGET_ia64__
#undef __TARGET_m68k__
#undef __TARGET_microblaze__
#undef __TARGET_mips__
#undef __TARGET_nios__
#undef __TARGET_nios2__
#undef __TARGET_powerpc__
#undef __TARGET_sh__
#undef __TARGET_sh64__
#undef __TARGET_sparc__
#undef __TARGET_ubicom32__
#undef __TARGET_v850__
#undef __TARGET_vax__
#undef __TARGET_x86_64__
#undef __TARGET_xtensa__

/* Target Architecture Features and Options */
#define __TARGET_ARCH__ "i386"
#define __FORCE_OPTIONS_FOR_ARCH__ 1
#undef __CONFIG_GENERIC_386__
#undef __CONFIG_386__
#undef __CONFIG_486__
#undef __CONFIG_586__
#undef __CONFIG_586MMX__
#define __CONFIG_686__ 1
#undef __CONFIG_PENTIUMII__
#undef __CONFIG_PENTIUMIII__
#undef __CONFIG_PENTIUM4__
#undef __CONFIG_K6__
#undef __CONFIG_K7__
#undef __CONFIG_ELAN__
#undef __CONFIG_CRUSOE__
#undef __CONFIG_WINCHIPC6__
#undef __CONFIG_WINCHIP2__
#undef __CONFIG_CYRIXIII__
#undef __CONFIG_NEHEMIAH__
#define __TARGET_SUBARCH__ "i686"

/* Using ELF file format */
#define __ARCH_LITTLE_ENDIAN__ 1

/* Using Little Endian */
#define __ARCH_HAS_MMU__ 1
#define __ARCH_USE_MMU__ 1
#define __UCLIBC_HAS_FLOATS__ 1
#define __UCLIBC_HAS_FPU__ 1
#define __DO_C99_MATH__ 1
#undef __DO_XSI_MATH__
#undef __UCLIBC_HAS_FENV__
#define __UCLIBC_HAS_LONG_DOUBLE_MATH__ 1
#undef __KERNEL_HEADERS__
#undef __HAVE_DOT_CONFIG__

/* General Library Settings */
#undef __DOPIC__
#define __HAVE_SHARED__ 1
#undef __FORCE_SHAREABLE_TEXT_SEGMENTS__
#undef __LDSO_LDD_SUPPORT__
#undef __LDSO_CACHE_SUPPORT__
#undef __LDSO_PRELOAD_ENV_SUPPORT__
#undef __LDSO_PRELOAD_FILE_SUPPORT__
#undef __LDSO_BASE_FILENAME__
#undef __LDSO_STANDALONE_SUPPORT__
#undef __LDSO_PRELINK_SUPPORT__
#undef __UCLIBC_STATIC_LDCONFIG__
#undef __LDSO_RUNPATH__
#undef __LDSO_SEARCH_INTERP_PATH__
#undef __LDSO_LD_LIBRARY_PATH__
#undef __LDSO_NO_CLEANUP__
#define __UCLIBC_CTOR_DTOR__ 1
#undef __LDSO_GNU_HASH_SUPPORT__
#undef __HAS_NO_THREADS__
#undef __LINUXTHREADS_OLD__
#undef __LINUXTHREADS_NEW__
#define __UCLIBC_HAS_THREADS_NATIVE__ 1
#define __UCLIBC_HAS_THREADS__ 1
#undef __UCLIBC_HAS_TLS__
#undef __PTHREADS_DEBUG_SUPPORT__
#undef __UCLIBC_HAS_SYSLOG__
#undef __UCLIBC_HAS_LFS__
#undef __MALLOC__
#undef __MALLOC_SIMPLE__
#undef __MALLOC_STANDARD__
#undef __MALLOC_GLIBC_COMPAT__
#undef __UCLIBC_DYNAMIC_ATEXIT__
#undef __COMPAT_ATEXIT__
#undef __UCLIBC_SUSV3_LEGACY__
#undef __UCLIBC_SUSV3_LEGACY_MACROS__
#define __UCLIBC_SUSV4_LEGACY__ 1
#undef __UCLIBC_STRICT_HEADERS__
#undef __UCLIBC_HAS_STUBS__
#undef __UCLIBC_HAS_SHADOW__
#undef __UCLIBC_HAS_PROGRAM_INVOCATION_NAME__
#undef __UCLIBC_HAS___PROGNAME__
#undef __UCLIBC_HAS_PTY__
#undef __ASSUME_DEVPTS__
#undef __UNIX98PTY_ONLY__
#undef __UCLIBC_HAS_GETPT__
#undef __UCLIBC_HAS_LIBUTIL__
#undef __UCLIBC_HAS_TM_EXTENSIONS__
#undef __UCLIBC_HAS_TZ_CACHING__
#undef __UCLIBC_HAS_TZ_FILE__
#undef __UCLIBC_HAS_TZ_FILE_READ_MANY__
#undef __UCLIBC_TZ_FILE_PATH__
#undef __UCLIBC_FALLBACK_TO_ETC_LOCALTIME__

/* Advanced Library Settings */
#undef __UCLIBC_PWD_BUFFER_SIZE__
#undef __UCLIBC_GRP_BUFFER_SIZE__

/* Support various families of functions */
#undef __UCLIBC_LINUX_MODULE_26__
#undef __UCLIBC_LINUX_MODULE_24__
#undef __UCLIBC_LINUX_SPECIFIC__
#undef __UCLIBC_HAS_GNU_ERROR__
#undef __UCLIBC_BSD_SPECIFIC__
#undef __UCLIBC_HAS_BSD_ERR__
#undef __UCLIBC_HAS_OBSOLETE_BSD_SIGNAL__
#undef __UCLIBC_HAS_OBSOLETE_SYSV_SIGNAL__
#undef __UCLIBC_NTP_LEGACY__
#undef __UCLIBC_SV4_DEPRECATED__
#undef __UCLIBC_HAS_REALTIME__
#undef __UCLIBC_HAS_ADVANCED_REALTIME__
#undef __UCLIBC_HAS_EPOLL__
#undef __UCLIBC_HAS_XATTR__
#undef __UCLIBC_HAS_PROFILING__
#undef __UCLIBC_HAS_CRYPT_IMPL__
#undef __UCLIBC_HAS_SHA256_CRYPT_IMPL__
#undef __UCLIBC_HAS_SHA512_CRYPT_IMPL__
#undef __UCLIBC_HAS_CRYPT__
#undef __UCLIBC_HAS_NETWORK_SUPPORT__
#undef __UCLIBC_HAS_SOCKET__
#undef __UCLIBC_HAS_IPV4__
#undef __UCLIBC_HAS_IPV6__
#undef __UCLIBC_HAS_RPC__
#undef __UCLIBC_USE_NETLINK__
#undef __UCLIBC_SUPPORT_AI_ADDRCONFIG__
#undef __UCLIBC_HAS_BSD_RES_CLOSE__
#undef __UCLIBC_HAS_COMPAT_RES_STATE__
#undef __UCLIBC_HAS_EXTRA_COMPAT_RES_STATE__
#undef __UCLIBC_HAS_RESOLVER_SUPPORT__
#undef __UCLIBC_HAS_LIBRESOLV_STUB__
#undef __UCLIBC_HAS_LIBNSL_STUB__

/* String and Stdio Support */
#undef __UCLIBC_HAS_STRING_GENERIC_OPT__
#undef __UCLIBC_HAS_STRING_ARCH_OPT__
#define __UCLIBC_HAS_CTYPE_TABLES__ 1
#define __UCLIBC_HAS_CTYPE_SIGNED__ 1
#undef __UCLIBC_HAS_CTYPE_UNSAFE__
#define __UCLIBC_HAS_CTYPE_CHECKED__ 1
#undef __UCLIBC_HAS_CTYPE_ENFORCED__
#define __UCLIBC_HAS_WCHAR__ 1
#define  __UCLIBC_HAS_LOCALE__ 1
#undef __UCLIBC_HAS_HEXADECIMAL_FLOATS__
#undef __UCLIBC_HAS_GLIBC_CUSTOM_PRINTF__
#undef __UCLIBC_PRINTF_SCANF_POSITIONAL_ARGS__
#undef __UCLIBC_HAS_SCANF_GLIBC_A_FLAG__
#undef __UCLIBC_HAS_STDIO_BUFSIZ_NONE__
#define __UCLIBC_HAS_STDIO_BUFSIZ_256__ 1
#undef __UCLIBC_HAS_STDIO_BUFSIZ_512__
#undef __UCLIBC_HAS_STDIO_BUFSIZ_1024__
#undef __UCLIBC_HAS_STDIO_BUFSIZ_2048__
#undef __UCLIBC_HAS_STDIO_BUFSIZ_4096__
#undef __UCLIBC_HAS_STDIO_BUFSIZ_8192__
#define __UCLIBC_HAS_STDIO_BUILTIN_BUFFER_NONE__ 1
#undef __UCLIBC_HAS_STDIO_BUILTIN_BUFFER_4__
#undef __UCLIBC_HAS_STDIO_BUILTIN_BUFFER_8__
#undef __UCLIBC_HAS_STDIO_SHUTDOWN_ON_ABORT__
#undef __UCLIBC_HAS_STDIO_GETC_MACRO__
#undef __UCLIBC_HAS_STDIO_PUTC_MACRO__
#undef __UCLIBC_HAS_STDIO_AUTO_RW_TRANSITION__
#undef __UCLIBC_HAS_FOPEN_LARGEFILE_MODE__
#undef __UCLIBC_HAS_FOPEN_EXCLUSIVE_MODE__
#undef __UCLIBC_HAS_FOPEN_CLOSEEXEC_MODE__
#undef __UCLIBC_HAS_GLIBC_CUSTOM_STREAMS__
#undef __UCLIBC_HAS_PRINTF_M_SPEC__
#undef __UCLIBC_HAS_ERRNO_MESSAGES__
#undef __UCLIBC_HAS_SYS_ERRLIST__
#undef __UCLIBC_HAS_SIGNUM_MESSAGES__
#undef __UCLIBC_HAS_SYS_SIGLIST__
#undef __UCLIBC_HAS_GNU_GETOPT__
#undef __UCLIBC_HAS_STDIO_FUTEXES__
#undef __UCLIBC_HAS_GNU_GETSUBOPT__

/* Big and Tall */
#undef __UCLIBC_HAS_REGEX__
#undef __UCLIBC_HAS_REGEX_OLD__
#undef __UCLIBC_HAS_FNMATCH__
#undef __UCLIBC_HAS_FNMATCH_OLD__
#undef __UCLIBC_HAS_WORDEXP__
#undef __UCLIBC_HAS_NFTW__
#undef __UCLIBC_HAS_FTW__
#undef __UCLIBC_HAS_FTS__
#undef __UCLIBC_HAS_GLOB__
#undef __UCLIBC_HAS_GNU_GLOB__
#undef __UCLIBC_HAS_UTMPX__

/* Library Installation Options */
#undef __RUNTIME_PREFIX__
#undef __DEVEL_PREFIX__
#undef __MULTILIB_DIR__
#undef __HARDWIRED_ABSPATH__

/* Security options */
#undef __UCLIBC_BUILD_PIE__
#undef __UCLIBC_HAS_ARC4RANDOM__
#undef __UCLIBC_HAS_SSP__
#undef __UCLIBC_BUILD_RELRO__
#undef __UCLIBC_BUILD_NOW__
#undef __UCLIBC_BUILD_NOEXECSTACK__

/* Development/debugging options */
#undef __CROSS_COMPILER_PREFIX__
#undef __UCLIBC_EXTRA_CFLAGS__
#undef __DODEBUG__
#undef __DOSTRIP__
#undef __DOASSERTS__
#undef __SUPPORT_LD_DEBUG__
#undef __SUPPORT_LD_DEBUG_EARLY__
#undef __UCLIBC_MALLOC_DEBUGGING__
#undef __UCLIBC_HAS_BACKTRACE__
#undef __WARNINGS__
#undef __EXTRA_WARNINGS__
#undef __DOMULTI__
#undef __UCLIBC_MJN3_ONLY__

#define __UCLIBC_HAS_XLOCALE__ 1
#define NDEBUG 1