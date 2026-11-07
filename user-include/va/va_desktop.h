// VA-API on DesktopOS's GPUs, in place of upstream's <va/va_drm.h>. See ports/libva/README.md.

#pragma once

#include <va/va.h>

#ifdef __cplusplus
extern "C" {
#endif

// The display type a driver finds in VADriverContext::display_type for a display from
// vaGetDisplayDesktop. Upstream's types leave its major number unused. native_dpy is null.
#define VA_DISPLAY_DESKTOP 0x90

// A display on the GPU whose VA driver is installed: radeonsi, over the amdgpu native context. Null
// only when memory runs out; vaInitialize fails when the machine has no such GPU. The driver opens
// the GPU itself, as RADV does, so the display holds no connection to it.
VADisplay vaGetDisplayDesktop(void);

#ifdef __cplusplus
}
#endif
