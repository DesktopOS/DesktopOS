/*
 * The parts of OpenBSD's <sys/cdefs.h> the vendored kernel sources use. See drivers/wireless.md.
 */
#ifndef _SYS_CDEFS_H_
#define _SYS_CDEFS_H_

#if defined(__cplusplus)
#define __BEGIN_DECLS extern "C" {
#define __END_DECLS }
#else
#define __BEGIN_DECLS
#define __END_DECLS
#endif

#define __BSD_VISIBLE 1
#define __POSIX_VISIBLE 200809
#define __XPG_VISIBLE 700
#define __ISO_C_VISIBLE 2011

#define __dead __attribute__((__noreturn__))
#define __packed __attribute__((__packed__))
#define __aligned(x) __attribute__((__aligned__(x)))
#define __unused __attribute__((__unused__))
#define __used __attribute__((__used__))
#define __predict_true(e) __builtin_expect(((e) != 0), 1)
#define __predict_false(e) __builtin_expect(((e) != 0), 0)
#define __bounded(x)
#define __statement(x) __extension__(x)
#define __P(protos) protos
#define __CONCAT(x, y) x##y
#define __STRING(x) #x
/* Clang predefines these two on Apple targets, where the native test builds. */
#undef __nonnull
#define __nonnull(x)
#define __returns_twice
#define __only_inline extern __inline __attribute__((__gnu_inline__))
#define __malloc
#define __attribute_format_printf(a, b) __attribute__((__format__(__printf__, a, b)))
#define __kprintf_attribute__(x)
#define __warn_unused_result __attribute__((__warn_unused_result__))
#define __maybe_unused __attribute__((__unused__))
#define __read_mostly
#define __section(x) __attribute__((__section__(x)))
#undef __weak
#define __weak __attribute__((__weak__))

#define __KERNEL_RCSID(n, s)
#define __RCSID(s)
#define __FBSDID(s)

#endif
