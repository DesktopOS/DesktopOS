/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Linux reference answers for the AMD GPU driver
 *   Tools
 **********************************************************/

// Runs on Linux with amdgpu bound, and prints what the kernel answers to each query RADV can make
// through Mesa's amdgpu native-context protocol, which virglrenderer passes to the kernel unchanged
// (amdgpu_renderer.c), and the capset virglrenderer builds for the device
// (amdgpu_renderer_probe). drivers/amdgpu answers the same queries; see drivers/gpu.md.
//
//   cc -O2 -o amdgpu-linux-query amdgpu-linux-query.c \
//      $(pkg-config --cflags --libs libdrm libdrm_amdgpu)
//   ./amdgpu-linux-query > amdgpu-query.txt
//
// Each answer is printed as the ioctl's return value and the returned structure's bytes as
// little-endian 32-bit words, sized by this machine's <amdgpu_drm.h>, since the driver must return
// the same bytes. A few fields are decoded to make the output easy to check by eye. Sensor, usage
// and timestamp answers change from run to run and are for reference only.

#include <amdgpu.h>
#include <amdgpu_drm.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>

static int fd = -1;

static void dump(const char *name, int result, const void *data, size_t size) {
  printf("%s: result %d", name, result);
  if (result) {
    printf(" (%s)\n", strerror(-result));
    return;
  }
  printf(", %zu bytes\n", size);
  const uint8_t *bytes = data;
  for (size_t at = 0; at < size; at += 4) {
    uint32_t word = 0;
    memcpy(&word, bytes + at, (size - at < 4) ? size - at : 4);
    printf("%s%08x", (at % 32) ? " " : "  ", word);
    if ((at % 32 == 28) || (at + 4 >= size)) {
      printf("\n");
    }
  }
}

// DRM_AMDGPU_INFO as virglrenderer issues it for a QUERY_INFO command.
static int query(struct drm_amdgpu_info *request, void *out, size_t size) {
  memset(out, 0, size);
  request->return_pointer = (uintptr_t)out;
  request->return_size = size;
  return drmCommandWrite(fd, DRM_AMDGPU_INFO, request, sizeof(*request));
}

static void simple(const char *name, uint32_t id, size_t size) {
  uint8_t out[4096];
  struct drm_amdgpu_info request = {.query = id};
  dump(name, query(&request, out, size), out, size);
}

static int openAmdgpu(void) {
  for (int minor = 128; minor < 192; ++minor) {
    char path[64];
    snprintf(path, sizeof(path), "/dev/dri/renderD%d", minor);
    int candidate = open(path, O_RDWR | O_CLOEXEC);
    if (candidate < 0) {
      continue;
    }
    drmVersionPtr version = drmGetVersion(candidate);
    if (version && !strcmp(version->name, "amdgpu")) {
      printf("device: %s, driver %s %d.%d.%d (%s)\n", path, version->name, version->version_major,
             version->version_minor, version->version_patchlevel, version->date);
      drmFreeVersion(version);
      return candidate;
    }
    drmFreeVersion(version);
    close(candidate);
  }
  return -1;
}

int main(void) {
  fd = openAmdgpu();
  if (fd < 0) {
    fprintf(stderr, "No amdgpu render node could be opened.\n");
    return 1;
  }

  // The capset, as amdgpu_renderer_probe fills it.
  uint32_t major = 0;
  uint32_t minor = 0;
  amdgpu_device_handle device;
  int result = amdgpu_device_initialize(fd, &major, &minor, &device);
  if (result) {
    fprintf(stderr, "amdgpu_device_initialize failed: %d\n", result);
    return 1;
  }
  printf("capset version: %u.%u\n", major, minor);
  uint32_t address32Hi = 0;
  result = amdgpu_query_sw_info(device, amdgpu_sw_info_address32_hi, &address32Hi);
  dump("capset address32_hi", result, &address32Hi, sizeof(address32Hi));
  struct amdgpu_buffer_size_alignments alignments;
  memset(&alignments, 0, sizeof(alignments));
  result = amdgpu_query_buffer_size_alignment(device, &alignments);
  dump("capset alignments", result, &alignments, sizeof(alignments));
  struct amdgpu_gpu_info gpuInfo;
  memset(&gpuInfo, 0, sizeof(gpuInfo));
  result = amdgpu_query_gpu_info(device, &gpuInfo);
  dump("capset gpu_info", result, &gpuInfo, sizeof(gpuInfo));
  const char *marketing = amdgpu_get_marketing_name(device);
  printf("capset marketing_name: %s\n", marketing ? marketing : "(none)");

  struct drm_amdgpu_info_device info;
  struct drm_amdgpu_info request = {.query = AMDGPU_INFO_DEV_INFO};
  result = query(&request, &info, sizeof(info));
  dump("DEV_INFO", result, &info, sizeof(info));
  if (!result) {
    printf("  family %u, external revision %u, chip revision %u, device %x, %u SEs, %u CUs, "
           "VA %llx-%llx, high VA %llx-%llx, alignment %u\n",
           info.family, info.external_rev, info.chip_rev, info.device_id, info.num_shader_engines,
           info.cu_active_number, (unsigned long long)info.virtual_address_offset,
           (unsigned long long)info.virtual_address_max, (unsigned long long)info.high_va_offset,
           (unsigned long long)info.high_va_max, info.virtual_address_alignment);
  }

  simple("MEMORY", AMDGPU_INFO_MEMORY, sizeof(struct drm_amdgpu_memory_info));
  simple("VRAM_GTT", AMDGPU_INFO_VRAM_GTT, sizeof(struct drm_amdgpu_info_vram_gtt));
#ifdef AMDGPU_INFO_MAX_IBS
  simple("MAX_IBS", AMDGPU_INFO_MAX_IBS, sizeof(uint32_t) * AMDGPU_HW_IP_NUM);
#endif

  for (uint32_t type = 0; type < AMDGPU_HW_IP_NUM; ++type) {
    char name[64];
    struct drm_amdgpu_info_hw_ip ip;
    struct drm_amdgpu_info ipRequest = {.query = AMDGPU_INFO_HW_IP_INFO};
    ipRequest.query_hw_ip.type = type;
    ipRequest.query_hw_ip.ip_instance = 0;
    result = query(&ipRequest, &ip, sizeof(ip));
    snprintf(name, sizeof(name), "HW_IP_INFO type %u", type);
    dump(name, result, &ip, sizeof(ip));
    if (!result) {
      printf("  version %u.%u, rings %x, IB alignment %u/%u\n", ip.hw_ip_version_major,
             ip.hw_ip_version_minor, ip.available_rings, ip.ib_start_alignment,
             ip.ib_size_alignment);
    }

    uint32_t count = 0;
    struct drm_amdgpu_info countRequest = {.query = AMDGPU_INFO_HW_IP_COUNT};
    countRequest.query_hw_ip.type = type;
    snprintf(name, sizeof(name), "HW_IP_COUNT type %u", type);
    result = query(&countRequest, &count, sizeof(count));
    dump(name, result, &count, sizeof(count));
  }

  // Every firmware type this header names, and the few beyond it a newer kernel might.
  for (uint32_t type = 0; type < 0x40; ++type) {
    char name[64];
    struct drm_amdgpu_query_fw firmware;
    struct drm_amdgpu_info fwRequest = {.query = AMDGPU_INFO_FW_VERSION};
    fwRequest.query_fw.fw_type = type;
    result = query(&fwRequest, &firmware, sizeof(firmware));
    if (result == -EINVAL) {
      continue;
    }
    snprintf(name, sizeof(name), "FW_VERSION type %u", type);
    dump(name, result, &firmware, sizeof(firmware));
  }

#ifdef AMDGPU_INFO_VIDEO_CAPS
  for (uint32_t type = AMDGPU_INFO_VIDEO_CAPS_DECODE; type <= AMDGPU_INFO_VIDEO_CAPS_ENCODE;
       ++type) {
    struct drm_amdgpu_info_video_caps caps;
    struct drm_amdgpu_info capsRequest = {.query = AMDGPU_INFO_VIDEO_CAPS};
    capsRequest.video_cap.type = type;
    result = query(&capsRequest, &caps, sizeof(caps));
    dump((type == AMDGPU_INFO_VIDEO_CAPS_DECODE) ? "VIDEO_CAPS decode" : "VIDEO_CAPS encode",
         result, &caps, sizeof(caps));
  }
#endif

  printf("-- Values below change between runs.\n");
  static const struct {
    const char *name;
    uint32_t type;
  } kSensors[] = {
      {"SENSOR GFX_SCLK", AMDGPU_INFO_SENSOR_GFX_SCLK},
      {"SENSOR GFX_MCLK", AMDGPU_INFO_SENSOR_GFX_MCLK},
      {"SENSOR GPU_TEMP", AMDGPU_INFO_SENSOR_GPU_TEMP},
      {"SENSOR GPU_LOAD", AMDGPU_INFO_SENSOR_GPU_LOAD},
      {"SENSOR GPU_AVG_POWER", AMDGPU_INFO_SENSOR_GPU_AVG_POWER},
      {"SENSOR VDDNB", AMDGPU_INFO_SENSOR_VDDNB},
      {"SENSOR VDDGFX", AMDGPU_INFO_SENSOR_VDDGFX},
      {"SENSOR STABLE_PSTATE_GFX_SCLK", AMDGPU_INFO_SENSOR_STABLE_PSTATE_GFX_SCLK},
      {"SENSOR STABLE_PSTATE_GFX_MCLK", AMDGPU_INFO_SENSOR_STABLE_PSTATE_GFX_MCLK},
  };
  for (size_t index = 0; index < sizeof(kSensors) / sizeof(kSensors[0]); ++index) {
    uint32_t value = 0;
    struct drm_amdgpu_info sensorRequest = {.query = AMDGPU_INFO_SENSOR};
    sensorRequest.sensor_info.type = kSensors[index].type;
    result = query(&sensorRequest, &value, sizeof(value));
    dump(kSensors[index].name, result, &value, sizeof(value));
  }
  simple("TIMESTAMP", AMDGPU_INFO_TIMESTAMP, sizeof(uint64_t));
  simple("VRAM_USAGE", AMDGPU_INFO_VRAM_USAGE, sizeof(uint64_t));
  simple("VIS_VRAM_USAGE", AMDGPU_INFO_VIS_VRAM_USAGE, sizeof(uint64_t));
  simple("GTT_USAGE", AMDGPU_INFO_GTT_USAGE, sizeof(uint64_t));
  simple("NUM_BYTES_MOVED", AMDGPU_INFO_NUM_BYTES_MOVED, sizeof(uint64_t));
  simple("NUM_EVICTIONS", AMDGPU_INFO_NUM_EVICTIONS, sizeof(uint64_t));
  simple("NUM_VRAM_CPU_PAGE_FAULTS", AMDGPU_INFO_NUM_VRAM_CPU_PAGE_FAULTS, sizeof(uint64_t));
#ifdef AMDGPU_INFO_GPUVM_FAULT
  simple("GPUVM_FAULT", AMDGPU_INFO_GPUVM_FAULT, sizeof(struct drm_amdgpu_info_gpuvm_fault));
#endif

  amdgpu_device_deinitialize(device);
  close(fd);
  return 0;
}
