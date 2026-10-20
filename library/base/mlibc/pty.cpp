/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pseudoterminals
 *   Desktop Base Library
 **********************************************************/
#include <base/files.h>
#include <errno.h>
#include <pty.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// openpty() and login_tty() over the descriptor table's pseudoterminals (see
// services/terminal.md#pseudoterminals). forkpty() has no fork to build on: start a program on the
// slave end with posix_spawn instead.
extern "C" int openpty(int *master, int *slave, char *name, const struct termios *mode,
                       const struct winsize *window) {
  const auto *files = desktop::base::fileOperations();
  if (!files || !files->terminal) {
    errno = ENOSYS;
    return -1;
  }

  int descriptors[2] = {-1, -1};
  if (auto error = files->terminal(descriptors)) {
    errno = error;
    return -1;
  }

  // The caller's buffer for the name has no stated size; BSD and glibc assume it holds a path.
  int error = name ? files->terminalName(descriptors[0], name, 64) : 0;
  if (!error && ((mode && tcsetattr(descriptors[1], TCSANOW, mode)) ||
                 (window && ioctl(descriptors[0], TIOCSWINSZ, window)))) {
    error = errno ? errno : EIO;
  }
  if (error) {
    close(descriptors[0]);
    close(descriptors[1]);
    errno = error;
    return -1;
  }

  *master = descriptors[0];
  *slave = descriptors[1];
  return 0;
}

extern "C" int login_tty(int descriptor) {
  for (int standard = 0; standard < 3; ++standard) {
    if ((descriptor != standard) && (dup2(descriptor, standard) < 0)) {
      return -1;
    }
  }
  if (descriptor > 2) {
    close(descriptor);
  }
  return 0;
}
