#pragma once

// Native platform hooks used by the generated DoomGeneric overlays.
#ifdef __cplusplus
extern "C" {
#endif
void DG_ReportError(const char *message);
void DG_SetMouseCapture(int enabled);
int DG_GetMouse(int *buttons, int *dx, int *dy);
#ifdef __cplusplus
}
#endif
