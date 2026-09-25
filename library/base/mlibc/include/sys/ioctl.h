/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Terminal control requests
 *   Desktop Base Library
 **********************************************************/
#pragma once

// A C library header that mlibc does not ship, so the port supplies it beside its abi-bits.

#ifdef __cplusplus
extern "C" {
#endif

// The request values follow the Linux ABI used by mlibc's public headers. Only terminal window
// sizing is implemented; the libc sysdep rejects other requests.
#define TIOCGWINSZ 0x5413
#define TIOCSWINSZ 0x5414

int ioctl(int descriptor, unsigned long request, ...);

#ifdef __cplusplus
}
#endif
