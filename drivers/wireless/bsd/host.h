/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   OpenBSD compatibility layer: the host boundary
 *   Desktop Drivers
 **********************************************************/
#pragma once

// What the OpenBSD compatibility layer needs from the program it runs in: threads, one lock, sleep
// queues, clocks, memory, entropy and a log. The layer's C side, compiled with only the
// compatibility headers, calls these; host.cpp implements them with the C++ library, so the same
// layer runs in a driver and in a native test. Nothing here includes a C library header.
//
// The lock is OpenBSD's kernel lock. Every call into OpenBSD code holds it, and only
// bsd_host_sleep gives it up while waiting. See drivers/wireless.md.

#ifdef __cplusplus
#include <cstddef>
#include <cstdint>
extern "C" {
#elif defined(_KERNEL)
// The OpenBSD environment's own types, which differ from the C library's in uint64_t's spelling.
#include <sys/types.h>
#else
#include <stddef.h>
#include <stdint.h>
#endif

void bsd_host_lock(void);
void bsd_host_unlock(void);

// Whether the calling thread holds the lock.
int bsd_host_locked(void);

// Releases the lock, waits until bsd_host_wakeup names `channel` or `nanoseconds` pass, and takes
// the lock back. Zero waits without a time limit. Returns 0 when woken and 1 when the time ran out.
int bsd_host_sleep(const volatile void *channel, uint64_t nanoseconds);

// Wakes threads sleeping on `channel`: every one, or only the longest waiting when `one` is set.
void bsd_host_wakeup(const volatile void *channel, int one);

// Starts a thread that takes the lock, calls `function(argument)` and releases the lock when it
// returns. Returns 0 on success.
int bsd_host_thread(void (*function)(void *), void *argument, const char *name);

// Waits without giving up the lock, as OpenBSD's DELAY does: spinning for a millisecond or less,
// which drivers polling a register expect to be short, and sleeping for longer.
void bsd_host_delay(uint64_t microseconds);

uint64_t bsd_host_uptime(void);   // nanoseconds since an arbitrary point, never going back
uint64_t bsd_host_realtime(void); // nanoseconds since 1970

void *bsd_host_allocate(size_t size, int zero);
void bsd_host_free(void *memory);

// Memory a device can reach: zeroed, contiguous on the bus, aligned there to `alignment` (a power
// of two no larger than a page), with its bus address written to `address`. Null if none is left.
void *bsd_host_dma_allocate(size_t size, size_t alignment, uint64_t *address);
void bsd_host_dma_free(void *memory, size_t size);

// The bus address of a byte of memory from bsd_host_dma_allocate, and how many bytes from it on are
// contiguous on the bus. Zero for memory that did not come from there.
size_t bsd_host_dma_address(const void *memory, uint64_t *address);

// Where the three calls above go. Until a program names an allocator they use the heap, and a
// byte's bus address is its own address: enough for anything that never hands memory to a device,
// such as the simulator and the native tests.
struct bsd_host_dma {
  void *(*allocate)(size_t size, size_t alignment, uint64_t *address);
  void (*free)(void *memory, size_t size);
  size_t (*address)(const void *memory, uint64_t *address);
};
void bsd_host_set_dma(const struct bsd_host_dma *dma);

// Reads the firmware file a driver names, as OpenBSD's loadfirmware does, into memory from
// bsd_host_allocate. Returns 0, or nonzero if it cannot be read. Until a program names a reader,
// every file is missing.
int bsd_host_firmware(const char *name, void **data, size_t *size);
void bsd_host_set_firmware(int (*reader)(const char *name, void **data, size_t *size));
void bsd_host_random(void *buffer, size_t size);

// Levels as OpenBSD's syslog numbers them: 3 is an error, 4 a warning, 6 information, 7 debug.
void bsd_host_log(int level, const char *text);

// Where bsd_host_log writes: standard error until the program names another sink.
void bsd_host_set_log(void (*sink)(int level, const char *text));
__attribute__((__noreturn__)) void bsd_host_panic(const char *text);

// Ends the program after logging `text`, for a driver whose device has stopped and works again only
// from the start. The Device Manager resets the device and starts the driver again
// (drivers/README.md#when-a-driver-ends).
__attribute__((__noreturn__)) void bsd_host_start_over(const char *text);

#ifdef __cplusplus
}
#endif
