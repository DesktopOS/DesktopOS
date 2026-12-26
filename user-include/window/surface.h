#pragma once

#include <desktop/export.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// A window's buffers drawn on the GPU, for a Vulkan driver's window-system code: a connection of
// its own to a window (Window.connect in services/compositor/window.capnp), through which it
// attaches GPU memory as buffers and commits them. Calls block the calling thread until the
// compositor answers, and any thread may call at once. See services/windows.md, Buffers drawn on a
// GPU.
typedef struct desktop_window_surface desktop_window_surface;

// A window's configuration, in pixels: its logical size at its scale, which is in 120ths; and the
// fastest and slowest its output refreshes, in thousandths of a hertz, equal at a fixed rate, apart
// with variable refresh, and both zero where the output reports none.
typedef struct desktop_window_configuration {
  uint32_t width;
  uint32_t height;
  uint32_t scale;
  uint32_t generation;
  uint32_t refresh_millihertz;
  uint32_t slowest_refresh_millihertz;
} desktop_window_configuration;

// A connection to the window `channel` reaches, made with Window.connect on it. The channel stays
// the caller's, and is used only for this call. Null if it reaches no window or the window refused.
Export desktop_window_surface *desktop_window_surface_connect(uint64_t channel);

// Another connection to the same window, made through this one.
Export desktop_window_surface *desktop_window_surface_duplicate(desktop_window_surface *surface);

// Closes the connection. Buffers attached through it are released once nothing shows them.
Export void desktop_window_surface_close(desktop_window_surface *surface);

// The window's configuration now. -1 if the window has gone.
Export int desktop_window_surface_configuration(desktop_window_surface *surface,
                                                desktop_window_configuration *configuration);

// One of a buffer's memory planes after its pixels, as Vulkan's vkGetImageSubresourceLayout gives
// it for a layout named by a DRM format modifier: its offset in the memory and its rows' pitch,
// which for AMD's DCC metadata is in pixels of the surface.
typedef struct desktop_window_plane {
  uint32_t offset;
  uint32_t pitch;
} desktop_window_plane;

// How a buffer's 32-bit pixels are laid out (PixelFormat in services/compositor/window.capnp):
// B8G8R8A8 with the alpha unused; B8G8R8A8 with the color premultiplied by the alpha, which the
// compositor blends over what is beneath the window; or A2R10G10B10 with the alpha unused.
#define DESKTOP_WINDOW_FORMAT_XRGB8888 0
#define DESKTOP_WINDOW_FORMAT_ARGB8888 1
#define DESKTOP_WINDOW_FORMAT_XRGB2101010 2

// Makes the GPU memory a descriptor stands for (libgpu's desktop_gpu_resource_export) a buffer of
// the window: `width` by `height` pixels in `format`, one of the DESKTOP_WINDOW_FORMAT_ values,
// `stride` bytes apart from `offset`, tiled as the DRM format modifier `modifier` says, with
// `plane_count` more of the layout's memory planes after the pixels in `planes`: none for linear
// and plain tiles, and the compression metadata of a layout with DCC. The descriptor is left open.
// 0, with `buffer` set, on success, and -1 otherwise, as where the compositor composes on the CPU.
Export int desktop_window_surface_attach(desktop_window_surface *surface, int descriptor,
                                         uint32_t width, uint32_t height, uint32_t stride,
                                         uint32_t offset, uint64_t modifier,
                                         const desktop_window_plane *planes, uint32_t plane_count,
                                         uint32_t format, uint32_t *buffer);

// What the pixels of the window's next commit and later ones are (Window.setColor): `primaries`
// one of the DESKTOP_WINDOW_PRIMARIES_ values and `transfer` one of the DESKTOP_WINDOW_TRANSFER_
// ones, `parameters` skcms's seven, g, a, b, c, d, e and f, for DESKTOP_WINDOW_TRANSFER_PARAMETRIC,
// two for DESKTOP_WINDOW_TRANSFER_PQ and _HLG, the light of the content's diffuse white and the
// brightest it holds, in cd/m², each zero where it does not say, one for
// DESKTOP_WINDOW_TRANSFER_EXTENDED_SRGB, how many times ordinary white its brightest is, from 1 to
// 125, and ignored otherwise. DESKTOP_WINDOW_PRIMARIES_PREFERRED are those of the space the
// window's output composes in, with DESKTOP_WINDOW_TRANSFER_SRGB, or on an output lit in HDR
// DESKTOP_WINDOW_TRANSFER_EXTENDED_SRGB at the output's headroom. A window that never says is sRGB.
// 0 on success, and -1 if the window has gone or refused it. See services/color.md, Describing a
// window's pixels.
#define DESKTOP_WINDOW_PRIMARIES_SRGB 0
#define DESKTOP_WINDOW_PRIMARIES_DISPLAY_P3 1
#define DESKTOP_WINDOW_PRIMARIES_ADOBE_RGB 2
#define DESKTOP_WINDOW_PRIMARIES_BT2020 3
#define DESKTOP_WINDOW_PRIMARIES_PREFERRED 0xff
#define DESKTOP_WINDOW_TRANSFER_SRGB 0
#define DESKTOP_WINDOW_TRANSFER_LINEAR 1
#define DESKTOP_WINDOW_TRANSFER_GAMMA22 2
#define DESKTOP_WINDOW_TRANSFER_BT1886 3
#define DESKTOP_WINDOW_TRANSFER_PARAMETRIC 4
#define DESKTOP_WINDOW_TRANSFER_PQ 5
#define DESKTOP_WINDOW_TRANSFER_HLG 6
#define DESKTOP_WINDOW_TRANSFER_EXTENDED_SRGB 7
Export int desktop_window_surface_set_color(desktop_window_surface *surface, uint32_t primaries,
                                            uint32_t transfer, const float *parameters);

// Disposes of a buffer. -1 while it is shown, and for a buffer the window does not have.
Export int desktop_window_surface_release(desktop_window_surface *surface, uint32_t buffer);

// What desktop_window_surface_commit returns besides 0 and -1: the window's configuration changed
// from the generation committed for, and the buffer was not shown.
#define DESKTOP_WINDOW_RECONFIGURED 1

// A rectangle of a buffer, in its pixels from its top left.
typedef struct desktop_window_rectangle {
  int32_t x;
  int32_t y;
  uint32_t width;
  uint32_t height;
} desktop_window_rectangle;

// The most rectangles a commit passes on as they are; more become the one that bounds them all.
#define DESKTOP_WINDOW_MOST_DAMAGE 16

// When a commit is to be shown, and when the one before it was. Times are microseconds on the
// monotonic clock, CLOCK_MONOTONIC's.
//
// `target` is the earliest the buffer is to be shown, or with DESKTOP_WINDOW_TIMING_RELATIVE in
// `flags`, how long after the window's previous commit was shown; zero for as soon as it can be.
// It is shown at the first refresh at or after that time, or with DESKTOP_WINDOW_TIMING_NEAREST, at
// the refresh nearest it; with variable refresh, about at it. See Window.commit's `target`.
//
// The commit sets `shown`, when the window's previous commit reached the screen, zero where it was
// not shown, and `deadline`, the latest the next commit can arrive to make the next refresh, zero
// where nothing predicts one.
#define DESKTOP_WINDOW_TIMING_RELATIVE 1
#define DESKTOP_WINDOW_TIMING_NEAREST 2
typedef struct desktop_window_timing {
  uint64_t target;
  uint32_t flags;
  uint64_t shown;
  uint64_t deadline;
} desktop_window_timing;

// Shows a buffer, whose pixels must be finished, drawn at `scale` for configuration `generation`,
// `width` by `height` pixels, and waits until the compositor has drawn it for the screen, or until
// it is on the screen where a buffer it replaced may be read until then (see Window.commit). The
// `damage_count` rectangles in `damage` are where it differs from the buffer the window showed
// before, clipped to the buffer; with none, all of it does. `timing`, which may be null, says when
// it is to be shown and is told when the previous commit was. Up to `capacity` buffers the
// compositor no longer reads are written to `released`, and how many to `released_count`; a commit
// releases at most the buffer it replaced. 0 on success, DESKTOP_WINDOW_RECONFIGURED, or -1 if the
// window has gone or refused it.
Export int desktop_window_surface_commit(desktop_window_surface *surface, uint32_t buffer,
                                         uint32_t scale, uint32_t generation, uint32_t width,
                                         uint32_t height, const desktop_window_rectangle *damage,
                                         size_t damage_count, desktop_window_timing *timing,
                                         uint32_t *released, size_t capacity,
                                         size_t *released_count);

#ifdef __cplusplus
}
#endif
