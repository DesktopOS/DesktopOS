/*
 * atomic(9) over the compiler's builtins.
 */
#ifndef _SYS_ATOMIC_H_
#define _SYS_ATOMIC_H_

#include <sys/types.h>

#define atomic_inc_int(p) ((void)__atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST))
#define atomic_dec_int(p) ((void)__atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST))
#define atomic_inc_long(p) ((void)__atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST))
#define atomic_dec_long(p) ((void)__atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST))
#define atomic_add_int(p, v) ((void)__atomic_add_fetch((p), (v), __ATOMIC_SEQ_CST))
#define atomic_sub_int(p, v) ((void)__atomic_sub_fetch((p), (v), __ATOMIC_SEQ_CST))
#define atomic_add_long(p, v) ((void)__atomic_add_fetch((p), (v), __ATOMIC_SEQ_CST))
#define atomic_sub_long(p, v) ((void)__atomic_sub_fetch((p), (v), __ATOMIC_SEQ_CST))
#define atomic_inc_int_nv(p) __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define atomic_dec_int_nv(p) __atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST)
#define atomic_add_int_nv(p, v) __atomic_add_fetch((p), (v), __ATOMIC_SEQ_CST)
#define atomic_sub_int_nv(p, v) __atomic_sub_fetch((p), (v), __ATOMIC_SEQ_CST)
#define atomic_add_long_nv(p, v) __atomic_add_fetch((p), (v), __ATOMIC_SEQ_CST)
#define atomic_sub_long_nv(p, v) __atomic_sub_fetch((p), (v), __ATOMIC_SEQ_CST)
#define atomic_setbits_int(p, b) ((void)__atomic_or_fetch((p), (b), __ATOMIC_SEQ_CST))
#define atomic_clearbits_int(p, b) ((void)__atomic_and_fetch((p), ~(b), __ATOMIC_SEQ_CST))
#define atomic_load_int(p) __atomic_load_n((p), __ATOMIC_SEQ_CST)
#define atomic_load_long(p) __atomic_load_n((p), __ATOMIC_SEQ_CST)
#define atomic_store_int(p, v) __atomic_store_n((p), (v), __ATOMIC_SEQ_CST)
#define atomic_store_long(p, v) __atomic_store_n((p), (v), __ATOMIC_SEQ_CST)
#define atomic_swap_uint(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#define atomic_swap_ptr(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)

static inline unsigned int atomic_cas_uint(volatile unsigned int *p, unsigned int expected,
                                           unsigned int desired) {
  __atomic_compare_exchange_n(p, &expected, desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
  return expected;
}
static inline void *atomic_cas_ptr(volatile void *p, void *expected, void *desired) {
  __atomic_compare_exchange_n((void *volatile *)p, &expected, desired, 0, __ATOMIC_SEQ_CST,
                              __ATOMIC_SEQ_CST);
  return expected;
}

#define membar_enter() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define membar_exit() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define membar_producer() __atomic_thread_fence(__ATOMIC_RELEASE)
#define membar_consumer() __atomic_thread_fence(__ATOMIC_ACQUIRE)
#define membar_sync() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define membar_enter_after_atomic() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define membar_exit_before_atomic() __atomic_thread_fence(__ATOMIC_SEQ_CST)

#endif
