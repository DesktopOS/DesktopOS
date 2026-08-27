/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Terminal control requests
 *   Desktop Base Library
 **********************************************************/
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// The request values are part of the Linux ABI used by mlibc's public headers. Only terminal
// window sizing has a meaning on DesktopOS yet; other requests are rejected by the libc sysdep.
#define TIOCGWINSZ 0x5413
#define TIOCSWINSZ 0x5414

int ioctl(int descriptor, unsigned long request, ...);

#ifdef __cplusplus
}
#endif
