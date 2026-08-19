#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void *mi_malloc(size_t size);
void *mi_malloc_aligned(size_t size, size_t alignment);
void *mi_calloc(size_t count, size_t size);
void *mi_calloc_aligned(size_t count, size_t size, size_t alignment);
void mi_free(void *pointer);
void *mi_realloc(void *pointer, size_t size);
void *mi_realloc_aligned(void *pointer, size_t size, size_t alignment);
size_t mi_usable_size(const void *pointer);
void mi_thread_init(void);
void mi_thread_done(void);

#ifdef __cplusplus
}
#endif
