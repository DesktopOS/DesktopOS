#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void *calloc(size_t count, size_t size);
void free(void *pointer);
void *malloc(size_t size);
void *realloc(void *pointer, size_t size);
void *memalign(size_t alignment, size_t size);
size_t malloc_usable_size(void *pointer);

#ifdef __cplusplus
}
#endif
