#pragma once

#include <desktop/export.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct desktop_gpu desktop_gpu;
typedef struct desktop_gpu_context desktop_gpu_context;
typedef struct desktop_gpu_resource desktop_gpu_resource;

// The protocols a GPU may speak, as drivers/gpu.capnp's GpuProtocol numbers them.
#define DESKTOP_GPU_PROTOCOL_VENUS 0
#define DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE 1
#define DESKTOP_GPU_PROTOCOL_XE_NATIVE 2
#define DESKTOP_GPU_PROTOCOL_ASAHI_NATIVE 3

typedef struct desktop_gpu_capabilities {
  const char *device;
  uint32_t protocol;
  const void *capset;
  size_t capset_size;
  uint32_t capset_version;
  uint32_t blob_alignment;
  uint32_t max_timelines;
  uint64_t aperture_size;
  // The DRM format modifiers desktop_gpu_resource_present accepts besides linear, most preferred
  // first. Valid until the GPU is closed.
  const uint64_t *present_modifiers;
  size_t present_modifier_count;
} desktop_gpu_capabilities;

// The first `gpu/*` device speaking `protocol`, a DESKTOP_GPU_PROTOCOL_* value, which the program
// must declare `devices:gpu` to open. Its resources cannot be presented. Null if none does.
Export desktop_gpu *desktop_gpu_open(uint32_t protocol);

// The GPU of `display/0`, whatever protocol it speaks, for presenting on that display's outputs,
// which the program must declare `devices:display` to open. Null if the display has none.
Export desktop_gpu *desktop_gpu_open_display(void);

// One lit output of the display a GPU was reached through: its identifier, which
// desktop_gpu_presentation's `output` names, the mode it is lit at, and its connector's name, such
// as "eDP" or "HDMI-A-1", cut to fit and NUL-terminated.
typedef struct desktop_gpu_display_output {
  uint32_t identifier;
  uint32_t width;
  uint32_t height;
  uint32_t refresh_millihertz;
  char connector[32];
} desktop_gpu_display_output;

// The display's lit outputs as they are now, in identifier order: `*count` says how many `outputs`
// holds, and is set to how many there are, of which as many as fit are written. Asked again, the
// answer follows displays plugged in, taken away, lit and put out. -1 for a GPU that is not a
// display's, or if the display cannot be asked.
Export int desktop_gpu_display_outputs(desktop_gpu *gpu, desktop_gpu_display_output *outputs,
                                       uint32_t *count);
Export void desktop_gpu_close(desktop_gpu *gpu);
Export int desktop_gpu_get_capabilities(desktop_gpu *gpu, desktop_gpu_capabilities *capabilities);

// What of the GPU is powered, what keeps it on and how it is clocked, in a few lines for a person
// to read, NUL-terminated and cut to fit `capacity`. The length of the whole report, which may be
// more than was written, or -1 if the driver has none to give.
Export int desktop_gpu_power_report(desktop_gpu *gpu, char *report, size_t capacity);

// One of the rings a GPU's clients' work runs on, as its driver names it ("graphics ring", "video
// decode ring"), cut to fit; how many submissions it holds; and how long it has been empty, in
// microseconds, zero while it holds work, since the work of `idle_after` finished. A stretch is
// counted in the reading's `idle` only once it ends.
typedef struct desktop_gpu_ring_state {
  char name[32];
  uint32_t pending;
  uint64_t idle_now;
  char idle_after[64];
} desktop_gpu_ring_state;

// How long the ring at `ring` in the reading's `rings` sat empty between the work of one program,
// `before`, and the next submission, `after`'s, since its driver started: how many stretches, how
// long in all, and how many lasted under 0.1, 0.5, 1, 2, 5, 10 and 20 ms, and longer. A program is
// named as the driver knows the maker of its context, cut to fit; an empty name is the driver's
// own work.
#define DESKTOP_GPU_IDLE_LENGTHS 8
typedef struct desktop_gpu_ring_idle {
  uint32_t ring;
  char before[64];
  char after[64];
  uint64_t count;
  uint64_t microseconds;
  uint64_t lengths[DESKTOP_GPU_IDLE_LENGTHS];
} desktop_gpu_ring_idle;

// How many submissions one program made to the ring at `ring` in the reading's `rings` since its
// driver started, and how long they held it, as the driver measures it.
typedef struct desktop_gpu_ring_work {
  uint32_t ring;
  char application[64];
  uint64_t submissions;
  uint64_t microseconds;
} desktop_gpu_ring_work;

// A GPU's clocks and load now, and what each of its rings has done since its driver started, for a
// watcher to difference. The caller sets `rings`, `idle` and `work` to arrays of `ring_capacity`,
// `idle_capacity` and `work_capacity` entries, any of which may be zero; desktop_gpu_power_sample
// fills up to that many and sets the counts to how many there are, over every ring.
typedef struct desktop_gpu_power_reading {
  // In MHz, zero where unknown.
  uint32_t graphics_mhz;
  uint32_t fabric_mhz;
  // The percent of recent time the graphics engine was busy, as the GPU's firmware reports it, or
  // -1.
  int32_t busy;
  // Whether the graphics engine is powered.
  uint32_t graphics_on;
  desktop_gpu_ring_state *rings;
  size_t ring_capacity;
  size_t ring_count;
  desktop_gpu_ring_idle *idle;
  size_t idle_capacity;
  size_t idle_count;
  desktop_gpu_ring_work *work;
  size_t work_capacity;
  size_t work_count;
} desktop_gpu_power_reading;

// Fills `reading`, as desktop_gpu_power_reading describes. -1 if the driver has none to give.
Export int desktop_gpu_power_sample(desktop_gpu *gpu, desktop_gpu_power_reading *reading);

// A context named `name` with `timelines` timelines, timeline zero included, or null. The calling
// process pays for the memory the driver allocates for it (Gpu.createContext's payer).
Export desktop_gpu_context *desktop_gpu_context_create(desktop_gpu *gpu, const char *name,
                                                       uint32_t timelines);
Export void desktop_gpu_context_destroy(desktop_gpu_context *context);
// Returns once the command is queued to the device, ahead of anything this process queues after it.
// `completion` identifies the submission to desktop_gpu_completed.
Export int desktop_gpu_submit(desktop_gpu_context *context, const void *command, size_t size,
                              uint32_t timeline, const uint64_t *dependencies,
                              size_t dependency_count, uint64_t *completion);

// Whether a submission made on `timeline` has completed, GPU work included: 1 if it has, 0 if not
// yet, and -1 if the context was lost. Sends no message.
Export int desktop_gpu_completed(desktop_gpu_context *context, uint32_t timeline,
                                 uint64_t completion);

// A value that changes whenever a submission of the context completes or the context is lost.
// Read it, check what desktop_gpu_completed says, and if unmet wait for it to change.
Export uint32_t desktop_gpu_progress_generation(desktop_gpu_context *context);

// Waits until the progress generation differs from `generation`, or `timeout` nanoseconds pass
// (UINT64_MAX waits indefinitely). Returns 1 on timeout and 0 otherwise, including early wakeups,
// so callers recheck their condition.
Export int desktop_gpu_wait_progress(desktop_gpu_context *context, uint32_t generation,
                                     uint64_t timeout);

// A sync file: a descriptor that becomes readable once each of `count` submissions of `context`,
// named by the timelines and completions desktop_gpu_submit gave, has completed, as a Linux
// sync_file does once its fence has signaled. It holds an event end, so it can be duplicated,
// watched by poll() and epoll, and passed to another process, and its holders can watch it but not
// signal it. A thread of this library's makes it readable. A lost context's submissions count as
// completed, and so does every submission of a destroyed context. With no submissions, or only
// completed ones, it is readable at once. -1 on failure. See library/gpu/README.md#sync-files.
Export int desktop_gpu_sync_file_export(desktop_gpu_context *context, const uint32_t *timelines,
                                        const uint64_t *completions, size_t count, int *descriptor);

// The submissions a sync file from desktop_gpu_sync_file_export on `context` waits for, so that
// work submitted on the same context can be ordered after them, as a submission on their own
// timeline already is, rather than waited for on the processor. Writes up to `capacity` of them
// and returns how many there are, 0 once it is readable. -1 if the descriptor is not a sync file
// this context made, which the caller waits for by its readiness instead.
Export int desktop_gpu_sync_file_submissions(desktop_gpu_context *context, int descriptor,
                                             uint32_t *timelines, uint64_t *completions,
                                             size_t capacity);

Export desktop_gpu_resource *desktop_gpu_resource_create(desktop_gpu_context *context,
                                                         uint32_t memory, uint32_t flags,
                                                         uint64_t blob_id, uint64_t size);
Export void desktop_gpu_resource_destroy(desktop_gpu_resource *resource);
Export uint32_t desktop_gpu_resource_command_id(const desktop_gpu_resource *resource);
// The resource's size in bytes, as its driver gives it.
Export uint64_t desktop_gpu_resource_size(const desktop_gpu_resource *resource);
Export void *desktop_gpu_resource_map(desktop_gpu_resource *resource, void *address, size_t *size);
Export int desktop_gpu_resource_unmap(desktop_gpu_resource *resource);

// The pageset behind a mappable resource, for another process to map, as a handle the caller owns,
// with its size in bytes and the desktop::MemoryCache mode mappings of it must use. Nothing is
// mapped here. The pageset carries the rights to duplicate, transfer, observe, read and write. The
// driver revokes it when the resource is destroyed. -1 for a resource that cannot be mapped.
Export int desktop_gpu_resource_pages(desktop_gpu_resource *resource, uint64_t *pages,
                                      uint64_t *size, uint32_t *cache);

// A descriptor standing for the resource, the DesktopOS form of a dma-buf: another channel to it,
// which the C library holds (see <base/files.h>'s wrapHandle). Whoever it reaches can do everything
// with the resource this process can. Where the driver can attach resources, the descriptor keeps
// the memory once the resource or its context is destroyed, and can still be attached. -1 where the
// driver cannot share resources.
Export int desktop_gpu_resource_export(desktop_gpu_resource *resource, int *descriptor);

// The resource a descriptor from desktop_gpu_resource_export stands for, driven through `gpu`,
// which must be a connection to the driver that made it, and able to do what resources made
// through `gpu` can: be presented, if `gpu` is a display's. Its command ID names it only in command
// streams of the context that made it. The descriptor is left open. Destroying the import closes
// only its own channel, and an import keeps the memory as a descriptor does. Null if it holds no
// GPU resource.
Export desktop_gpu_resource *desktop_gpu_resource_import(desktop_gpu *gpu, int descriptor);

// The resource a descriptor from desktop_gpu_resource_export stands for, made a resource of
// `context` too, so its command ID names it in that context's command streams and they can use its
// memory, as a dma-buf imported into another process's GPU address space. The descriptor is left
// open. The memory lasts until every context holding it has destroyed its resource and every
// descriptor for it is closed, and does not count against `context`'s. The result cannot be mapped.
// Null if the descriptor holds no resource of this context's driver, or the driver cannot share
// resources.
Export desktop_gpu_resource *desktop_gpu_resource_attach(desktop_gpu_context *context,
                                                         int descriptor);

// Pixel formats for presentation, as virtio-gpu numbers them: 32 bits a pixel, blue in the lowest
// byte, with alpha or an unused byte on top. And one virtio-gpu has no number for: ten bits each of
// blue, green and red from the lowest, and two of alpha on top (Vulkan's A2R10G10B10_UNORM_PACK32),
// which the AMD display scans out for a wide composition (services/color.md).
#define DESKTOP_GPU_FORMAT_B8G8R8A8 1
#define DESKTOP_GPU_FORMAT_B8G8R8X8 2
#define DESKTOP_GPU_FORMAT_A2R10G10B10 0x100

// Returns only once the resource is on the screen, for a caller that cannot read the progress page
// of the context that made it, as with an import.
#define DESKTOP_GPU_PRESENT_WAIT 1

// One plane of `height` rows of `width` pixels, `stride` bytes apart, from `offset` bytes into the
// resource, DESKTOP_GPU_PRESENT_* flags, its layout as a DRM format modifier: zero for linear, or
// one of the GPU's present_modifiers, and the identifier of the output to show it on, as
// desktop_gpu_display_outputs gives it. It must be that output's lit size. A layout carrying
// compression metadata the display reads has it `meta_offset` bytes into the resource, in rows
// `meta_pitch` apart: the modifier's second plane, as Vulkan's vkGetImageSubresourceLayout gives
// it, whose pitch for AMD's DCC is in pixels of the surface. Both are zero for any other layout.
typedef struct desktop_gpu_presentation {
  uint32_t width;
  uint32_t height;
  uint32_t format;
  uint32_t stride;
  uint32_t offset;
  uint32_t flags;
  uint64_t modifier;
  uint32_t output;
  uint32_t meta_offset;
  uint32_t meta_pitch;
} desktop_gpu_presentation;

// Shows the resource on an output of the display whose GPU this is, if it was made or imported
// through desktop_gpu_open_display's GPU rather than a gpu device. The pixels must be finished.
// With `*timeline` zero it is on the screen on return; otherwise it is once desktop_gpu_completed
// says `*completion` has completed on `*timeline`, and whatever was shown before it on that output
// is then no longer read. -1 if it cannot be shown, including while the output is blanked or not
// lit.
Export int desktop_gpu_resource_present(desktop_gpu_resource *resource,
                                        const desktop_gpu_presentation *presentation,
                                        uint32_t *timeline, uint64_t *completion);

// Transfers ownership of cache lines between the guest CPU and an external GPU renderer, with the
// cacheWriteback and cacheInvalidate system calls, which do nothing on x86-64.
Export int desktop_gpu_mapping_writeback(const void *address, size_t size);
Export int desktop_gpu_mapping_invalidate(void *address, size_t size);

#ifdef __cplusplus
}
#endif
