#pragma once

// Native platform hooks used by the generated overlays and sound module.
#ifdef __cplusplus
extern "C" {
#endif
void DG_ReportError(const char *message);
void DG_SetMouseCapture(int enabled);
int DG_GetMouse(int *buttons, int *dx, int *dy);
int DG_OpenSound(int prefix);
void DG_CloseSound(void);
#ifdef __cplusplus
}
#endif
