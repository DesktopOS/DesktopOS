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

static void destroyDisplay(VADisplayContextP display) {
  if (!display)
    return;
  free(display->pDriverContext);
  free(display);
}

/* radeonsi is the only VA driver, and serves an AMD GPU through the amdgpu native context. A
 * machine without one has no driver to name, which fails vaInitialize rather than loading a driver
 * that would find no GPU. */
static VAStatus getDriverNames(VADisplayContextP display, char **drivers, unsigned *count) {
  (void)display;
  desktop_gpu *gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE);
  if (!gpu) {
    *count = 0;
    return VA_STATUS_ERROR_UNKNOWN;
  }
  desktop_gpu_close(gpu);

  if (*count < 1)
    return VA_STATUS_ERROR_UNKNOWN;
  drivers[0] = strdup("radeonsi");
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
  return display;
}
