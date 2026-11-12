// Where openrsync meets DesktopOS: starting the other side without fork, and the modes it sends
// from a system without permissions. See README.md.
#include "config.h"

#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "extern.h"

#include "desktop.h"

extern char **environ;

// Upstream forks, puts its end of the socket pair on the child's standard input and output, and
// executes the command fargs_cmdline() gives: the remote shell, or for a local transfer `rsync
// --server`, which the Loader resolves to this system's rsync. Here posix_spawnp starts it with the
// same socket, which the child reads, writes and polls itself
// (user-include/base/spawn.h).
pid_t desktop_spawn_server(struct opts *opts, const struct fargs *fargs, int fd) {
  struct sess sess;
  memset(&sess, 0, sizeof(sess));
  sess.opts = opts;
  char **args = fargs_cmdline(&sess, fargs, NULL);

  // Upstream's report of the command.
  if (verbose > 1) {
    char *message = strdup("opening connection using:");
    char *joined = NULL;
    int count = 0;
    for (; args[count] != NULL && message != NULL; count++) {
      if (asprintf(&joined, "%s %s", message, args[count]) < 0) {
        break;
      }
      free(message);
      message = joined;
    }
    LOG0("%s%s (%d args)", message != NULL ? message : args[0], joined ? "" : " ...", count);
    free(message);
  }

  fflush(stdout);

  posix_spawn_file_actions_t actions;
  pid_t child;
  int result = posix_spawn_file_actions_init(&actions);
  if (result == 0) {
    result = posix_spawn_file_actions_adddup2(&actions, fd, STDIN_FILENO);
  }
  if (result == 0) {
    result = posix_spawn_file_actions_adddup2(&actions, fd, STDOUT_FILENO);
  }
  if (result == 0) {
    result = posix_spawnp(&child, args[0], &actions, NULL, args, environ);
  }
  if (result != 0) {
    errno = result;
    err(ERR_IPC, "exec on '%s'", args[0]);
  }
  posix_spawn_file_actions_destroy(&actions);

  for (int index = 0; args[index] != NULL; index++) {
    free(args[index]);
  }
  free(args);
  return child;
}

// Files have no permission bits here, so a mode says what anyone may do: 0777 for anything
// writable. Sent as it is, `rsync -a` would make everything it writes on the other side writable by
// everyone, so the umask is applied, as it would be to a file made here.
mode_t desktop_sent_mode(mode_t mode) {
  static mode_t mask = (mode_t)-1;
  if (mask == (mode_t)-1) {
    mask = umask(0);
    umask(mask);
  }
  return mode & ~(mask & 0777);
}
