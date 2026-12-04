#include <abi-bits/errno.h>
#include <mimalloc.h>
#include <mimalloc/prim.h>
#include <stdint.h>
#include <string.h>

enum { kPageSize = 4096 };

extern long __desktop_mimalloc_allocate(uintptr_t requested, size_t size, uintptr_t *address);
extern long __desktop_mimalloc_release(uintptr_t address, size_t size);
extern long __desktop_mimalloc_decommit(uintptr_t address, size_t size);
extern uint64_t __desktop_mimalloc_clock_millis(void);
extern void __desktop_mimalloc_stderr(const char *message, size_t length);
extern void __desktop_mimalloc_yield(void);

static uintptr_t alignUp(uintptr_t value, size_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

void _mi_prim_mem_init(mi_os_mem_config_t *config) {
  config->page_size = kPageSize;
  config->large_page_size = 0;
  config->alloc_granularity = kPageSize;
  config->physical_memory_in_kib = 0;
  config->virtual_address_bits = 48;
  config->has_overcommit = true;
  config->has_partial_free = true;
  config->has_virtual_reserve = false;
  config->has_transparent_huge_pages = false;
  mi_option_disable(mi_option_allow_large_os_pages);

  // A freed range of 1 MiB or more, a large page or a large allocation, goes back to the system at
  // once, as the Windows heap frees its blocks of about that size. Smaller ones wait for mimalloc's
  // purge delay and go at its next collect, which runs every 10,000 allocations that take its slow
  // path, so in an idle process they would wait indefinitely. See library/README.md, Allocation.
  mi_option_set(mi_option_arena_purge_immediate_size, 1024);
}

int _mi_prim_free(void *address, size_t size) {
  return (int)__desktop_mimalloc_release((uintptr_t)address, size);
}

// Every allocation is readable and writable, its pages supplied when first touched, so a range
// asked for uncommitted (as pages with an alignment above 64 KiB are, from the OS directly) is
// allocated the same way, and committing it later has nothing to do.
int _mi_prim_alloc(void *hint, size_t size, size_t alignment, bool commit, bool allow_large,
                   bool *is_large, bool *is_zero, void **address) {
  (void)commit;
  (void)allow_large;
  *address = NULL;
  *is_large = false;
  *is_zero = true;

  if (alignment < kPageSize) {
    alignment = kPageSize;
  }
  if (size > SIZE_MAX - alignment) {
    return ENOMEM;
  }

  uintptr_t allocation = 0;
  uintptr_t requested = (uintptr_t)hint;
  if (requested && !(requested & (alignment - 1))) {
    long error = __desktop_mimalloc_allocate(requested, size, &allocation);
    if (!error) {
      *address = (void *)allocation;
      return 0;
    }
  }

  size_t total = size + alignment;
  long error = __desktop_mimalloc_allocate(0, total, &allocation);
  if (error) {
    return (int)error;
  }

  uintptr_t aligned = alignUp(allocation, alignment);
  size_t prefix = aligned - allocation;
  size_t suffix = total - prefix - size;
  if (prefix) {
    __desktop_mimalloc_release(allocation, prefix);
  }
  if (suffix) {
    __desktop_mimalloc_release(aligned + size, suffix);
  }

  *address = (void *)aligned;
  return 0;
}

int _mi_prim_commit(void *address, size_t size, bool *is_zero) {
  (void)address;
  (void)size;
  *is_zero = false;
  return 0;
}

// Purging memory mimalloc no longer uses gives its pages back to the system, so a process's heap
// shrinks after a peak rather than staying at it. A decommitted range stays allocated and reads as
// zero when next touched, as MADV_DONTNEED leaves it in upstream's Unix primitives, so it needs no
// recommitting.
int _mi_prim_decommit(void *address, size_t size, bool *needs_recommit) {
  *needs_recommit = false;
  return (int)__desktop_mimalloc_decommit((uintptr_t)address, size);
}

// There is no lazy discard, which MADV_FREE gives elsewhere, so a reset frees the pages at once.
int _mi_prim_reset(void *address, size_t size) {
  return (int)__desktop_mimalloc_decommit((uintptr_t)address, size);
}

int _mi_prim_reuse(void *address, size_t size) {
  (void)address;
  (void)size;
  return 0;
}

int _mi_prim_guard(void *address, size_t size, bool set, bool is_committed) {
  (void)address;
  (void)size;
  (void)set;
  (void)is_committed;
  return ENOSYS;
}

int _mi_prim_alloc_huge_os_pages(void *hint, size_t size, int numa_node, bool *is_zero,
                                 void **address) {
  (void)hint;
  (void)size;
  (void)numa_node;
  *is_zero = false;
  *address = NULL;
  return ENOSYS;
}

size_t _mi_prim_numa_node(void) { return 0; }

size_t _mi_prim_numa_node_count(void) { return 1; }

mi_msecs_t _mi_prim_clock_now(void) { return __desktop_mimalloc_clock_millis(); }

void _mi_prim_process_info(mi_process_info_t *info) { memset(info, 0, sizeof(*info)); }

void _mi_prim_out_stderr(const char *message) {
  __desktop_mimalloc_stderr(message, strlen(message));
}

int _mi_prim_getenv(const char *name,
                    char *result, // NOLINT(readability-non-const-parameter)
                    size_t result_size) {
  (void)name;
  (void)result;
  (void)result_size;
  return 0;
}

bool _mi_prim_random_buf(void *buffer, size_t length) {
  (void)buffer;
  (void)length;
  return false;
}

void _mi_prim_thread_init_auto_done(void) {}
void _mi_prim_thread_done_auto_done(void) {}
void _mi_prim_thread_associate_default_theap(mi_theap_t *theap) { (void)theap; }

bool _mi_prim_thread_is_in_threadpool(void) { return false; }

void _mi_prim_thread_yield(void) { __desktop_mimalloc_yield(); }

bool _mi_prim_process_is_killed(void) { return false; }

bool _mi_is_redirected(void) { return false; }

bool _mi_allocator_init(const char **message) {
  if (message) {
    *message = NULL;
  }
  return true;
}

void _mi_allocator_done(void) {}
