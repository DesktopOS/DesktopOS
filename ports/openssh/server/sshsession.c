/*
 * SshSession: a connection once its client has logged in, and the shell and commands it starts.
 * SshServer starts one in SshLogin's place, under the sandbox profile of the key that logged in,
 * which is then what bounds everything it starts.
 *
 * It does what sshd-session.c's main does after logging in. See ../README.md#the-server.
 */
/* OpenSSH's headers need those before them. */
/* clang-format off */
#include "includes.h"

#include <sys/types.h>

#include <errno.h>
#include <paths.h>
#include <pty.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "xmalloc.h"
#include "sshbuf.h"
#include "sshkey.h"
#include "ssherr.h"
#include "packet.h"
#include "channels.h"
#include "kex.h"
#include "log.h"
#include "misc.h"
#include "servconf.h"
#include "hostfile.h"
#include "auth.h"
#include "session.h"
#include "monitor_wrap.h"

#include "server.h"
#include "../../../services/ssh/protocol.h"

/* How often SshServer hears that the client sent something, in seconds. */
#define INPUT_INTERVAL 10
/* clang-format on */

extern ServerOptions options;
extern Authctxt *the_authctxt;
extern struct ssh *the_active_state;
extern int privsep_is_preauth;

/*
 * A terminal for a session, which has no name outside this program: to the programs in it, it is
 * /dev/tty.
 */
int mm_pty_allocate(int *ptyfd, int *ttyfd, char *namebuf, size_t namebuflen) {
  if (openpty(ptyfd, ttyfd, NULL, NULL, NULL) == -1) {
    error("openpty: %s", strerror(errno));
    return 0;
  }
  strlcpy(namebuf, _PATH_TTY, namebuflen);
  return 1;
}

/* Lets go of a session's terminal once its program has ended. */
void mm_session_pty_cleanup2(Session *s) {
  if (s->ttyfd == -1)
    return;
  if (s->ptymaster != -1)
    close(s->ptymaster);
  s->ttyfd = -1;
}

/*
 * What the client typed, or sent a program or a forwarded port. SshServer keeps the computer awake
 * for a session in use, and cannot itself tell this from the rest of what a client sends.
 */
int session_input_data(int type, uint32_t sequence, struct ssh *ssh) {
  static time_t said;
  struct sshbuf *m;
  time_t now = monotime();

  if (said == 0 || now >= said + INPUT_INTERVAL) {
    said = now;
    if ((m = sshbuf_new()) == NULL)
      fatal_f("sshbuf_new failed");
    server_send(SSH_MESSAGE_INPUT, m);
    sshbuf_free(m);
  }
  return channel_input_data(type, sequence, ssh);
}

int main(void) {
  struct ssh *ssh;
  struct sshbuf *start, *state;
  struct passwd *pw;
  char *user;
  int r;

  ssh = server_begin("SshSession", &start);
  if ((r = sshbuf_get_cstring(start, &user, NULL)) != 0 || (r = sshbuf_froms(start, &state)) != 0)
    fatal_r(r, "parse");
  sshbuf_free(start);

  /* The connection is held under another number, and what starts here is given streams of its own.
   */
  if (stdfd_devnull(1, 1, 0) == -1)
    error("/dev/null: %s", strerror(errno));

  if ((pw = getpwuid(getuid())) != NULL)
    the_authctxt->pw = pwcopy(pw);
  else
    the_authctxt->pw = mm_getpwnamallow(ssh, user);
  the_authctxt->user = user;
  the_authctxt->valid = 1;
  the_authctxt->authenticated = 1;
  privsep_is_preauth = 0;

  if ((r = ssh_packet_set_state(ssh, state)) != 0)
    fatal_r(r, "ssh_packet_set_state");
  sshbuf_free(state);
  if (ssh->kex == NULL)
    fatal("the connection has no key exchange");
  server_set_kex(ssh);
  ssh_packet_set_authenticated(ssh);
  ssh_packet_set_timeout(ssh, options.client_alive_interval, options.client_alive_count_max);

  /* A profile may not see the home directory, and what starts here then starts in the root. */
  if (chdir(the_authctxt->pw->pw_dir) == -1 && chdir("/") == -1)
    error("chdir: %s", strerror(errno));

  do_authenticated(ssh, the_authctxt);
  ssh_packet_close(ssh);
  exit(0);
}

void cleanup_exit(int code) {
  if (the_active_state != NULL && the_authctxt != NULL)
    do_cleanup(the_active_state, the_authctxt);
  _exit(code);
}
