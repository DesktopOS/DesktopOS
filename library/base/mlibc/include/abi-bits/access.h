#ifndef _ABIBITS_ACCESS_H
#define _ABIBITS_ACCESS_H

#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4

/*
 * copy_file_range, which mlibc has <unistd.h> declare in its Linux option alone, which is not built
 * here. The C library provides it itself, and declares it here because <unistd.h> includes this
 * file. See services/files.md#copying-within-a-file-system.
 */
#if !__MLIBC_LINUX_OPTION && !defined(__MLIBC_ABI_ONLY) &&                                         \
    (defined(_DEFAULT_SOURCE) || defined(_GNU_SOURCE))
#include <bits/off_t.h>
#include <bits/size_t.h>
#include <bits/ssize_t.h>

#ifdef __cplusplus
extern "C" {
#endif

ssize_t copy_file_range(int __from, off_t *__fromOffset, int __into, off_t *__intoOffset,
                        size_t __size, unsigned int __flags);

#ifdef __cplusplus
}
#endif
#endif

#endif /* _ABIBITS_ACCESS_H */
