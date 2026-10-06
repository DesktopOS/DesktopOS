/*
 * mutex(9). Every caller already holds the kernel lock, and OpenBSD forbids sleeping with a mutex
 * held, so a mutex excludes nothing the kernel lock does not and is only checked.
 */
#ifndef _SYS_MUTEX_H_
#define _SYS_MUTEX_H_

#include <sys/systm.h>

struct mutex {
  int mtx_owned;
  int mtx_wantipl;
};

#define MUTEX_INITIALIZER(ipl) {0, (ipl)}
#define mtx_init(mtx, ipl) ((mtx)->mtx_owned = 0, (mtx)->mtx_wantipl = (ipl))
#define mtx_init_flags(mtx, ipl, name, flags) mtx_init(mtx, ipl)
#define mtx_enter(mtx) (KERNEL_ASSERT_LOCKED(), (mtx)->mtx_owned = 1)
#define mtx_enter_try(mtx) (KERNEL_ASSERT_LOCKED(), (mtx)->mtx_owned = 1, 1)
#define mtx_leave(mtx) ((mtx)->mtx_owned = 0)
#define MUTEX_ASSERT_LOCKED(mtx) KASSERT((mtx)->mtx_owned)
#define MUTEX_ASSERT_UNLOCKED(mtx) KASSERT(!(mtx)->mtx_owned)
#define mtx_owned(mtx) ((mtx)->mtx_owned)

#endif
