/*
 * The memory-management declarations the mbuf code refers to. Clusters come from the heap.
 */
#ifndef _UVM_UVM_EXTERN_H_
#define _UVM_UVM_EXTERN_H_
#include <sys/types.h>
struct kmem_pa_mode {
  int kp_dummy;
};
extern const struct kmem_pa_mode kp_dma_contig;
extern const struct kmem_pa_mode kp_dma;
extern const struct kmem_pa_mode kp_dma_zero;
extern const struct kmem_pa_mode kp_zero;
extern const struct kmem_pa_mode kp_none;
extern const struct kmem_pa_mode kp_mbuf_contig;
#define physmem bsd_physmem
extern long bsd_physmem;
#define atop(x) ((unsigned long)(x) >> PAGE_SHIFT)
#define ptoa(x) ((unsigned long)(x) << PAGE_SHIFT)
#endif
