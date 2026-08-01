/*
 * Desktop Kernel -- C11 aligned_alloc.
 *
 * runtime/malloc.c is dlmalloc 2.8.6, which predates C11 and so provides
 * memalign and posix_memalign but not aligned_alloc. libc++ 22 calls
 * aligned_alloc by name from libcxx/src/include/aligned_alloc.h to implement
 * the over-aligned operator new overloads; libc++ 8 reached for
 * posix_memalign, which is why this gap only appeared on the version bump.
 *
 * The two functions have identical signatures and dlmalloc's memalign already
 * satisfies the stricter C11 contract, so this is a rename rather than an
 * implementation. It is a separate file instead of a line in malloc.c to keep
 * that file a verbatim copy of dlmalloc.
 *
 * Note that C11 requires size to be a multiple of alignment. libc++ rounds up
 * before calling, so the requirement is met at the only call site that exists;
 * dlmalloc does not care either way.
 */

#include <stdlib.h>

void *memalign(size_t alignment, size_t size);

void *aligned_alloc(size_t alignment, size_t size) { return memalign(alignment, size); }
