/*
 * Copyright (C) 2026 Andrew Harper
 * SPDX-License-Identifier: MIT
 */

/* DesktopOS's VA-API display, in place of upstream's DRM, X11 and Wayland ones: it names the VA
 * driver for the machine's GPU, which the driver then opens itself through libgpu. */

#include <stdlib.h>
#include <string.h>

#include "sysdeps.h"
#include "va.h"
#include "va_backend.h"
#include "va_internal.h"

#include <gpu/native.h>
#include <va/va_desktop.h>
#include <va/va_drmcommon.h>

static void destroyDisplay(VADisplayContextP display) {
  if (!display)
    return;
  if (display->pDriverContext)
    free(display->pDriverContext->drm_state);
  free(display->pDriverContext);
  free(display);
}

/* Each VA driver serves the GPUs that speak one native-context protocol: radeonsi AMD's, Intel's
 * media driver Intel's. A machine with neither has no driver to name, which fails vaInitialize
 * rather than loading a driver that would find no GPU. */
static VAStatus getDriverNames(VADisplayContextP display, char **drivers, unsigned *count) {
  (void)display;
  static const struct {
    uint32_t protocol;
    const char *driver;
  } kDrivers[] = {
      {DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE, "radeonsi"},
      {DESKTOP_GPU_PROTOCOL_XE_NATIVE, "iHD"},
  };
  const char *name = NULL;
  for (size_t i = 0; i < sizeof(kDrivers) / sizeof(kDrivers[0]) && !name; i++) {
    desktop_gpu *gpu = desktop_gpu_open(kDrivers[i].protocol);
    if (gpu) {
      desktop_gpu_close(gpu);
      name = kDrivers[i].driver;
    }
  }
  if (!name || *count < 1) {
    *count = 0;
    return VA_STATUS_ERROR_UNKNOWN;
  }
  drivers[0] = strdup(name);
  *count = 1;
  return drivers[0] ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_ALLOCATION_FAILED;
}

__attribute__((visibility("default"))) VADisplay vaGetDisplayDesktop(void) {
  VADisplayContextP display = va_newDisplayContext();
  if (!display)
    return NULL;
  display->vaDestroy = destroyDisplay;
  display->vaGetDriverNames = getDriverNames;

  VADriverContextP driver = va_newDriverContext(display);
  if (!driver) {
    free(display);
    return NULL;
  }
  driver->native_dpy = NULL;
  driver->display_type = VA_DISPLAY_DESKTOP;
  /* A DRM state without a descriptor, which Intel's media driver takes to open the GPU itself.
   * radeonsi does not read it. */
  struct drm_state *drm = calloc(1, sizeof(*drm));
  if (!drm) {
    free(driver);
    free(display);
    return NULL;
  }
  drm->fd = -1;
  driver->drm_state = drm;
  return display;
}
