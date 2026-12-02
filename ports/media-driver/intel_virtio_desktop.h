/*
 * Copyright (C) Andrew Harper
 * SPDX-License-Identifier: MIT
 *
 * Mesa's Intel virtio layer, libintel_virtio.so, as Intel's media driver calls it: the Intel GPU
 * driver's xe native context behind a descriptor that stands in for a DRM device's. Copied into
 * the driver's DRM headers by tools/media-driver-port.py; see ports/media-driver/README.md.
 */
#ifndef INTEL_VIRTIO_DESKTOP_H
#define INTEL_VIRTIO_DESKTOP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Connects `fd`, any descriptor the process owns, to the GPU driver: 1 when it did, or a negative
 * errno, such as -EINVAL on a machine without an Intel GPU that speaks xe. */
int intel_virtio_init_fd(int fd);
/* Ends the connection intel_virtio_init_fd made, which leaves `fd` to its owner to close. */
void intel_virtio_unref_fd(int fd);
bool is_intel_virtio_fd(int fd);
bool intel_virtio_is_xe(int fd);
/* The PAT index the GPU driver gives compressed memory, or 0 where it compresses nothing. */
uint32_t intel_virtio_xe_compressed_pat(int fd);

/* ioctl(2) for a connected descriptor, -1 with errno set on failure; any other descriptor's call
 * is passed on to ioctl. */
int intel_virtio_ioctl(int fd, unsigned long request, void *argument);

/* A buffer's whole mapping, or MAP_FAILED, in place of mmap at DRM_IOCTL_XE_GEM_MMAP_OFFSET's
 * offset. */
void *intel_virtio_bo_mmap(int fd, uint32_t handle, size_t size, void *placed_address);
/* Undoes intel_virtio_bo_mmap, in place of munmap. */
int intel_virtio_bo_unmap(int fd, uint32_t handle);
/* An imported buffer's size, which lseek(SEEK_END) gives on Linux's dma-buf, or -1. */
int64_t intel_virtio_bo_size(int fd, uint32_t handle);

#ifdef __cplusplus
}
#endif

#endif
