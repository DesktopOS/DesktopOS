#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

uintptr_t __desktop_mimalloc_thread_id(void);

#ifdef __cplusplus
}
#endif

#define MI_PRIM_THREAD_ID() __desktop_mimalloc_thread_id()
#define MI_NO_GETENV 1
#define MI_NO_ALIGNED_HINT 1
#define MI_PRIM_HAS_ALLOCATOR_INIT 1
#define MI_PRIM_HAS_PROCESS_ATTACH 1
#define MI_TLS_RECURSE_GUARD 1
#define MI_THEAP_INITASNULL 1
