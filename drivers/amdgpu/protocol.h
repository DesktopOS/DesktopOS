/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU native-context protocol
 *   Desktop Drivers
 **********************************************************/
#pragma once

// Mesa's amdgpu native-context protocol, as its guest side (amdgpu_virtio) and virglrenderer's
// host side both define it: the capset (virgl_renderer_capset_drm, from drm_hw.h), the shared
// response memory and the commands (amdgpu_virtio_proto.h), the amdgpu kernel interface the
// commands carry (amdgpu_drm.h), and virtio-gpu's blob flags (virtgpu_drm.h). libdrm's amdgpu.h
// supplies the structures the capset and the heap reports embed. The headers are included rather
// than copied, so the driver and the client library cannot disagree on a layout. See
// drivers/gpu.md. amdgpu_virtio_proto.h uses drm_hw.h's request header without including
// it, so the order matters.
#define ENABLE_DRM_AMDGPU 1
// clang-format off
#include <virtio/virtio-gpu/drm_hw.h>
#include <common/virtio/amdgpu_virtio_proto.h>
// clang-format on
#include <drm-uapi/amdgpu_drm.h>
#include <drm-uapi/virtgpu_drm.h>
#undef ENABLE_DRM_AMDGPU

static_assert(sizeof(virgl_renderer_capset_drm) == 592);
static_assert(sizeof(drm_amdgpu_info_device) == 448);
