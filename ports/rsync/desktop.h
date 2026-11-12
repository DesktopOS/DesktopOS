#pragma once

// What tools/rsync-port.py's rewrites of upstream's main.c and flist.c call, defined in desktop.c.
// See README.md.
#include <sys/types.h>

struct opts;
struct fargs;

// Starts the remote shell, or for a local transfer the server, with `fd` as its standard input and
// output, in place of upstream's fork and exec. Returns the child's process ID, or ends the program
// if it cannot be started.
pid_t desktop_spawn_server(struct opts *opts, const struct fargs *fargs, int fd);

// The mode to send for a file whose stat reported `mode`.
mode_t desktop_sent_mode(mode_t mode);
