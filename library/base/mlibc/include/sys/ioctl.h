/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Terminal control requests
 *   Desktop Base Library
 **********************************************************/
#pragma once

// Here rather than in user-include, because this is one of the C library's own headers and mlibc
// ships no <sys/ioctl.h>: the port supplies what upstream leaves out, beside the abi-bits it
// supplies for the same reason.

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
