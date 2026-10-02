#pragma once

// Native error reporting used by the generated i_system overlay.
#ifdef __cplusplus
extern "C" {
#endif
void DG_ReportError(const char *message);
#ifdef __cplusplus
}
#endif
