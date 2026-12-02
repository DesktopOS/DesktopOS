#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The xe native context: the protocol Mesa's ANV speaks to the Intel GPU driver through
// a GPU context, shaped like the xe kernel interface (drm-uapi/xe_drm.h), whose constants, query
// layouts and flags it uses unchanged. See drivers/gpu.md#the-intel-native-context.
//
// Commands are framed as Mesa's vdrm frames them (src/virtio/virtio-gpu/drm_hw.h): each starts
// with a request header naming the command, its length in bytes and where in the context's
// response memory (its first blob) its response goes; the driver writes the response there, then
// the request's sequence number to the shared header. Every structure is a multiple of eight
// bytes, as vdrm aligns commands.

// The capset's context type, DesktopOS's own rather than one virtio-gpu assigns, and the
// protocol's version, which a client checks before anything else: a major version it does not
// know is refused.
#define DESKTOP_XE_CONTEXT_TYPE 0x4458u
#define DESKTOP_XE_VERSION_MAJOR 1u
#define DESKTOP_XE_VERSION_MINOR 1u

// The vdrm frame's headers, as drm_hw.h lays them out.
typedef struct desktop_xe_request {
  uint32_t cmd;
  uint32_t len;
  uint32_t seqno;
  uint32_t rsp_off;
} desktop_xe_request;

typedef struct desktop_xe_response {
  uint32_t len;
} desktop_xe_response;

// The capset's member for this context type, in virgl_renderer_capset_drm's union: the PCI
// identity, as Mesa's Intel virtio layer reads it, then the protocol's.
typedef struct desktop_xe_capset {
  uint32_t pci_bus;
  uint32_t pci_dev;
  uint32_t pci_func;
  uint32_t pci_revision_id;
  uint32_t pci_domain;
  uint32_t pci_device_id;
  // DESKTOP_XE_VERSION_MAJOR << 16 | DESKTOP_XE_VERSION_MINOR.
  uint32_t version;
  // The most exec queues one context may hold, each on a timeline of its own from 1.
  uint32_t max_queues;
  // The PAT index compressed memory is bound with, which the processor's write-back caching of
  // every buffer needs to be coherent (16, XE_CACHE_WB_COMPRESSION, in place of the ones Mesa's
  // tables name), or 0 where nothing may be compressed: the GPU has no flat CCS, or the driver
  // was told not to.
  uint32_t compressed_pat;
  uint32_t pad;
} desktop_xe_capset;

// The shared header at the start of the response memory: vdrm's (the last sequence number the
// driver finished, and where responses may start), then what the driver tells the client
// without being asked.
typedef struct desktop_xe_shared {
  uint32_t seqno;
  uint32_t rsp_mem_offset;
  // Incremented whenever the context is lost, as amdgpu's async_error is.
  uint32_t async_error;
  uint32_t pad;
  // The timelines whose queue was banned (reset by the GPU, or its context lost), bit per
  // timeline: what DRM_XE_EXEC_QUEUE_GET_PROPERTY_BAN reports.
  uint64_t banned_timelines;
} desktop_xe_shared;

enum desktop_xe_command {
  DESKTOP_XE_NOP = 1,
  DESKTOP_XE_DEVICE_QUERY,
  DESKTOP_XE_GEM_CREATE,
  DESKTOP_XE_VM_CREATE,
  DESKTOP_XE_VM_DESTROY,
  DESKTOP_XE_VM_BIND,
  DESKTOP_XE_EXEC_QUEUE_CREATE,
  DESKTOP_XE_EXEC_QUEUE_DESTROY,
  DESKTOP_XE_EXEC_QUEUE_GET_PROPERTY,
  DESKTOP_XE_EXEC,
};

// Every response but EXEC's, which has none, starts with the request's result: 0, or a negative
// errno as the xe ioctl would have returned it.
typedef struct desktop_xe_result {
  desktop_xe_response hdr;
  int32_t ret;
} desktop_xe_result;

// DRM_XE_DEVICE_QUERY_*: `size` bytes of the answer from `offset`, or with `size` 0 only its
// whole size, so an answer larger than the response memory comes in parts. `in` carries the
// query's own input: drm_xe_query_engine_cycles for ENGINE_CYCLES (its engine and clockid) and
// drm_xe_query_uc_fw_version for UC_FW_VERSION (its uc_type).
typedef struct desktop_xe_device_query {
  desktop_xe_request hdr;
  uint32_t query;
  uint32_t size;
  uint32_t offset;
  uint32_t in_size;
  uint8_t in[];
} desktop_xe_device_query;

typedef struct desktop_xe_device_query_response {
  desktop_xe_response hdr;
  int32_t ret;
  // The whole answer's size, and how much of it follows.
  uint32_t total_size;
  uint32_t len;
  uint8_t payload[];
} desktop_xe_device_query_response;

// DRM_IOCTL_XE_GEM_CREATE, for the blob `blob_id` the client then creates: system memory only
// (placement 1), with DRM_XE_GEM_CREATE_FLAG_* and DRM_XE_GEM_CPU_CACHING_*. A buffer made for
// one VM (`vm_id`) can be bound only there and is never shared.
typedef struct desktop_xe_gem_create {
  desktop_xe_request hdr;
  uint64_t size;
  uint32_t placement;
  uint32_t flags;
  uint32_t vm_id;
  uint32_t blob_id;
  uint16_t cpu_caching;
  uint16_t pad[3];
} desktop_xe_gem_create;

typedef struct desktop_xe_gem_create_response {
  desktop_xe_response hdr;
  int32_t ret;
  uint64_t size;
} desktop_xe_gem_create_response;

// DRM_IOCTL_XE_VM_CREATE with DRM_XE_VM_CREATE_FLAG_SCRATCH_PAGE or none; the long-running and
// fault modes are refused.
typedef struct desktop_xe_vm_create {
  desktop_xe_request hdr;
  uint32_t flags;
  uint32_t pad;
} desktop_xe_vm_create;

typedef struct desktop_xe_vm_create_response {
  desktop_xe_response hdr;
  int32_t ret;
  uint32_t vm_id;
  uint32_t pad;
} desktop_xe_vm_create_response;

typedef struct desktop_xe_vm_destroy {
  desktop_xe_request hdr;
  uint32_t vm_id;
  uint32_t pad;
} desktop_xe_vm_destroy;

// One of DRM_IOCTL_XE_VM_BIND's operations: DRM_XE_VM_BIND_OP_MAP, UNMAP or UNMAP_ALL, with
// DRM_XE_VM_BIND_FLAG_NULL, DUMPABLE or none. `res_id` names a blob by the command ID its
// resource reports (0 for a NULL map or an unmap); user pointers are refused.
typedef struct desktop_xe_bind_op {
  uint32_t res_id;
  uint16_t pat_index;
  uint16_t pad;
  uint64_t obj_offset;
  uint64_t range;
  uint64_t addr;
  uint32_t op;
  uint32_t flags;
} desktop_xe_bind_op;

// DRM_IOCTL_XE_VM_BIND: submitted on timeline 0 it is done when answered; on the timeline of a
// queue of class DRM_XE_ENGINE_CLASS_VM_BIND (`exec_queue_id`) it runs in that queue's order,
// after what that timeline's submission depends on.
typedef struct desktop_xe_vm_bind {
  desktop_xe_request hdr;
  uint32_t vm_id;
  uint32_t exec_queue_id;
  uint32_t num_binds;
  uint32_t pad;
  desktop_xe_bind_op ops[];
} desktop_xe_vm_bind;

// An engine, as drm_xe_engine_class_instance names it.
typedef struct desktop_xe_engine {
  uint16_t engine_class;
  uint16_t engine_instance;
  uint16_t gt_id;
  uint16_t pad;
} desktop_xe_engine;

// DRM_IOCTL_XE_EXEC_QUEUE_CREATE with width 1, its placements one engine class's, and the
// priority DRM_XE_EXEC_QUEUE_SET_PROPERTY_PRIORITY would set (0 to the highest CONFIG allows).
// Answered with the queue and the timeline its submissions go on.
typedef struct desktop_xe_exec_queue_create {
  desktop_xe_request hdr;
  uint32_t vm_id;
  uint32_t flags;
  uint16_t width;
  uint16_t num_placements;
  uint32_t priority;
  desktop_xe_engine instances[];
} desktop_xe_exec_queue_create;

typedef struct desktop_xe_exec_queue_create_response {
  desktop_xe_response hdr;
  int32_t ret;
  uint32_t exec_queue_id;
  uint32_t timeline;
} desktop_xe_exec_queue_create_response;

typedef struct desktop_xe_exec_queue_destroy {
  desktop_xe_request hdr;
  uint32_t exec_queue_id;
  uint32_t pad;
} desktop_xe_exec_queue_destroy;

// DRM_IOCTL_XE_EXEC_QUEUE_GET_PROPERTY: DRM_XE_EXEC_QUEUE_GET_PROPERTY_BAN.
typedef struct desktop_xe_exec_queue_get_property {
  desktop_xe_request hdr;
  uint32_t exec_queue_id;
  uint32_t property;
} desktop_xe_exec_queue_get_property;

typedef struct desktop_xe_exec_queue_get_property_response {
  desktop_xe_response hdr;
  int32_t ret;
  uint64_t value;
} desktop_xe_exec_queue_get_property_response;

// DRM_IOCTL_XE_EXEC of one batch at `address` in the queue's VM, or none (`num_batch_buffer` 0)
// for a submission that only completes in order: submitted on the queue's timeline. It has no
// response: a batch that cannot be submitted fails the submission, and a job the GPU could not
// finish bans the queue.
typedef struct desktop_xe_exec {
  desktop_xe_request hdr;
  uint32_t exec_queue_id;
  uint32_t num_batch_buffer;
  uint64_t address;
} desktop_xe_exec;

#ifdef __cplusplus
static_assert(sizeof(desktop_xe_request) == 16);
static_assert(sizeof(desktop_xe_shared) == 24);
static_assert(sizeof(desktop_xe_device_query) == 32);
static_assert(sizeof(desktop_xe_device_query_response) == 16);
static_assert(sizeof(desktop_xe_gem_create) == 48);
static_assert(sizeof(desktop_xe_gem_create_response) == 16);
static_assert(sizeof(desktop_xe_vm_create) == 24);
static_assert(sizeof(desktop_xe_vm_create_response) == 16);
static_assert(sizeof(desktop_xe_bind_op) == 40);
static_assert(sizeof(desktop_xe_vm_bind) == 32);
static_assert(sizeof(desktop_xe_exec_queue_create) == 32);
static_assert(sizeof(desktop_xe_exec_queue_create_response) == 16);
static_assert(sizeof(desktop_xe_exec_queue_get_property_response) == 16);
static_assert(sizeof(desktop_xe_exec) == 32);
}
#endif
