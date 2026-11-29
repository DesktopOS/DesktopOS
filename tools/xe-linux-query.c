/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Linux reference answers for an Intel Xe GPU
 *   Tools
 **********************************************************/

// Runs on Linux with the xe driver bound, and prints what the kernel answers to each
// DRM_IOCTL_XE_DEVICE_QUERY, the queries Mesa's ANV and Iris and Intel's media driver make as they
// start: the device's configuration, GTs, engines, memory regions, the GuC's hardware
// configuration table, the GT topology masks and the microcontrollers' firmware versions. It is the
// Intel counterpart of amdgpu-linux-query.c, for a driver that answers the same queries.
//
//   cc -O2 -o xe-linux-query tools/xe-linux-query.c
//   ./xe-linux-query [/dev/dri/renderD128] > xe-query.txt
//
// Each answer is printed as the ioctl's result and the returned bytes as little-endian 32-bit
// words, followed by a decoding of the fields this machine's <drm/xe_drm.h> names. The hardware
// configuration table is a list of key, length and values whose keys only the kernel's
// xe_guc_hwconfig_types.h names, so it is printed by number. Memory use and the engine cycle
// counter change from run to run and are for reference only.

#include <drm/xe_drm.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static int fd = -1;

static void dump(const void *data, size_t size) {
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

// Asks for a query's size, then its answer, the two calls every user of the query makes. The
// answer is returned in a buffer the caller frees, or null if either call failed.
static void *query(const char *name, uint32_t which, uint32_t *size) {
  struct drm_xe_device_query request = {.query = which};
  printf("%s:", name);
  if (ioctl(fd, DRM_IOCTL_XE_DEVICE_QUERY, &request)) {
    printf(" size query failed (%s)\n", strerror(errno));
    return NULL;
  }
  void *data = calloc(1, request.size ? request.size : 1);
  request.data = (uintptr_t)data;
  if (ioctl(fd, DRM_IOCTL_XE_DEVICE_QUERY, &request)) {
    printf(" query of %u bytes failed (%s)\n", request.size, strerror(errno));
    free(data);
    return NULL;
  }
  printf(" %u bytes\n", request.size);
  dump(data, request.size);
  *size = request.size;
  return data;
}

static const char *engineClass(uint16_t engineClass) {
  switch (engineClass) {
  case DRM_XE_ENGINE_CLASS_RENDER:
    return "render";
  case DRM_XE_ENGINE_CLASS_COPY:
    return "copy";
  case DRM_XE_ENGINE_CLASS_VIDEO_DECODE:
    return "video decode";
  case DRM_XE_ENGINE_CLASS_VIDEO_ENHANCE:
    return "video enhance";
  case DRM_XE_ENGINE_CLASS_COMPUTE:
    return "compute";
  default:
    return "other";
  }
}

static void config(void) {
  uint32_t size = 0;
  struct drm_xe_query_config *answer = query("CONFIG", DRM_XE_DEVICE_QUERY_CONFIG, &size);
  if (!answer) {
    return;
  }
  static const char *const names[] = {"revision and device", "flags", "minimum alignment",
                                      "virtual address bits", "highest queue priority"};
  for (uint32_t i = 0; i < answer->num_params; i++) {
    printf("  %s: 0x%llx\n", i < sizeof(names) / sizeof(names[0]) ? names[i] : "parameter",
           (unsigned long long)answer->info[i]);
  }
  free(answer);
}

static void gts(void) {
  uint32_t size = 0;
  struct drm_xe_query_gt_list *answer = query("GT_LIST", DRM_XE_DEVICE_QUERY_GT_LIST, &size);
  if (!answer) {
    return;
  }
  for (uint32_t i = 0; i < answer->num_gt; i++) {
    struct drm_xe_gt *gt = &answer->gt_list[i];
    printf("  gt %u: %s, tile %u, reference clock %u Hz, near memory 0x%llx, far 0x%llx,"
           " IP %u.%u.%u\n",
           gt->gt_id, gt->type == DRM_XE_QUERY_GT_TYPE_MEDIA ? "media" : "main", gt->tile_id,
           gt->reference_clock, (unsigned long long)gt->near_mem_regions,
           (unsigned long long)gt->far_mem_regions, gt->ip_ver_major, gt->ip_ver_minor,
           gt->ip_ver_rev);
  }
  free(answer);
}

static void engines(void) {
  uint32_t size = 0;
  struct drm_xe_query_engines *answer = query("ENGINES", DRM_XE_DEVICE_QUERY_ENGINES, &size);
  if (!answer) {
    return;
  }
  for (uint32_t i = 0; i < answer->num_engines; i++) {
    struct drm_xe_engine_class_instance *engine = &answer->engines[i].instance;
    printf("  %s %u on gt %u\n", engineClass(engine->engine_class), engine->engine_instance,
           engine->gt_id);
  }
  free(answer);
}

static void memoryRegions(void) {
  uint32_t size = 0;
  struct drm_xe_query_mem_regions *answer =
      query("MEM_REGIONS", DRM_XE_DEVICE_QUERY_MEM_REGIONS, &size);
  if (!answer) {
    return;
  }
  for (uint32_t i = 0; i < answer->num_mem_regions; i++) {
    struct drm_xe_mem_region *region = &answer->mem_regions[i];
    printf("  %s %u: minimum page %u, %llu bytes, %llu used, %llu visible to the CPU\n",
           region->mem_class == DRM_XE_MEM_REGION_CLASS_SYSMEM ? "system" : "VRAM",
           region->instance, region->min_page_size, (unsigned long long)region->total_size,
           (unsigned long long)region->used, (unsigned long long)region->cpu_visible_size);
  }
  free(answer);
}

static void hardwareConfiguration(void) {
  uint32_t size = 0;
  uint32_t *answer = query("HWCONFIG", DRM_XE_DEVICE_QUERY_HWCONFIG, &size);
  if (!answer) {
    return;
  }
  uint32_t words = size / 4;
  for (uint32_t at = 0; at + 2 <= words;) {
    uint32_t key = answer[at];
    uint32_t length = answer[at + 1];
    printf("  key %u:", key);
    for (uint32_t i = 0; i < length && at + 2 + i < words; i++) {
      printf(" %u", answer[at + 2 + i]);
    }
    printf("\n");
    at += 2 + length;
  }
  free(answer);
}

static void topology(void) {
  uint32_t size = 0;
  uint8_t *answer = query("GT_TOPOLOGY", DRM_XE_DEVICE_QUERY_GT_TOPOLOGY, &size);
  if (!answer) {
    return;
  }
  static const char *const names[] = {"",         "geometry subslices", "compute subslices",
                                      "L3 banks", "EUs per subslice",   "SIMD16 EUs per subslice"};
  for (uint32_t at = 0; at + sizeof(struct drm_xe_query_topology_mask) <= size;) {
    struct drm_xe_query_topology_mask *mask = (void *)(answer + at);
    printf("  gt %u %s:", mask->gt_id,
           mask->type < sizeof(names) / sizeof(names[0]) ? names[mask->type] : "other");
    for (uint32_t i = 0; i < mask->num_bytes; i++) {
      printf(" %02x", mask->mask[i]);
    }
    printf("\n");
    at += sizeof(*mask) + mask->num_bytes;
  }
  free(answer);
}

static void firmwareVersion(const char *name, uint16_t type) {
  struct drm_xe_query_uc_fw_version version = {.uc_type = type};
  struct drm_xe_device_query request = {
      .query = DRM_XE_DEVICE_QUERY_UC_FW_VERSION,
      .size = sizeof(version),
      .data = (uintptr_t)&version,
  };
  printf("UC_FW_VERSION %s:", name);
  if (ioctl(fd, DRM_IOCTL_XE_DEVICE_QUERY, &request)) {
    printf(" failed (%s)\n", strerror(errno));
    return;
  }
  printf(" %u.%u.%u, branch %u\n", version.major_ver, version.minor_ver, version.patch_ver,
         version.branch_ver);
}

static void engineCycles(void) {
  struct drm_xe_query_engine_cycles cycles = {
      .eci = {.engine_class = DRM_XE_ENGINE_CLASS_RENDER},
      .clockid = CLOCK_MONOTONIC,
  };
  struct drm_xe_device_query request = {
      .query = DRM_XE_DEVICE_QUERY_ENGINE_CYCLES,
      .size = sizeof(cycles),
      .data = (uintptr_t)&cycles,
  };
  printf("ENGINE_CYCLES render 0:");
  if (ioctl(fd, DRM_IOCTL_XE_DEVICE_QUERY, &request)) {
    printf(" failed (%s)\n", strerror(errno));
    return;
  }
  printf(" %u-bit counter at %llu, CPU monotonic %llu ns, read in %llu ns\n", cycles.width,
         (unsigned long long)cycles.engine_cycles, (unsigned long long)cycles.cpu_timestamp,
         (unsigned long long)cycles.cpu_delta);
}

// Answers this tool does not decode, by number, for queries newer than its decoding.
static void raw(const char *name, uint32_t which) {
  uint32_t size = 0;
  free(query(name, which, &size));
}

int main(int argc, char *argv[]) {
  const char *path = argc > 1 ? argv[1] : "/dev/dri/renderD128";
  fd = open(path, O_RDWR | O_CLOEXEC);
  if (fd < 0) {
    fprintf(stderr, "%s: %s\n", path, strerror(errno));
    return 1;
  }
  printf("Device %s\n", path);
  config();
  gts();
  engines();
  memoryRegions();
  hardwareConfiguration();
  topology();
  firmwareVersion("GuC submission", XE_QUERY_UC_TYPE_GUC_SUBMISSION);
  firmwareVersion("HuC", XE_QUERY_UC_TYPE_HUC);
  engineCycles();
  raw("OA_UNITS", 8);
  raw("PXP_STATUS", 9);
  raw("EU_STALL", 10);
  close(fd);
  return 0;
}
