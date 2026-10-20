/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pseudoterminals
 *   Desktop Base Library
 **********************************************************/
#pragma once

// A C library header that mlibc ships only with its BSD option, which this port leaves off, so the
// port supplies the two functions that need no fork. See library/base/mlibc/pty.cpp.
#include <sys/ioctl.h>
#include <termios.h>

#ifdef __cplusplus
extern "C" {
#endif

// A new pseudoterminal: descriptors on its master and slave ends, and optionally the slave's name,
// mode and window size. The name opens the slave end only in this process (see posix_openpt). An
// error sets errno and returns -1.
int openpty(int *master, int *slave, char *name, const struct termios *mode,
            const struct winsize *window);

// Makes `descriptor` this process's standard input, output and error, closing it. There are no
// sessions to start, so that is all it does.
int login_tty(int descriptor);

#ifdef __cplusplus
}
#endif
