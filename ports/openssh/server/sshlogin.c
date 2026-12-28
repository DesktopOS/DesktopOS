/*
 * SshLogin: the part of a connection before anyone has logged in, which reads what strangers send.
 * SshServer starts one for each connection with nothing to reach but the two sockets it is given,
 * and passes the connection to SshSession once a key's holder has shown who they are.
 *
 * It does what sshd-auth.c's main does. See ../README.md#the-server.
 */
/* OpenSSH's headers need those before them. */
/* clang-format off */
#include "includes.h"

#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <unistd.h>

#include <openssl/crypto.h>

#include "xmalloc.h"
#include "sshbuf.h"
#include "sshkey.h"
#include "ssherr.h"
#include "packet.h"
#include "kex.h"
#include "compat.h"
#include "dispatch.h"
#include "log.h"
#include "misc.h"
#include "servconf.h"
#include "hostfile.h"
#include "auth.h"

#include "server.h"
#include "../../../services/ssh/protocol.h"
/* clang-format on */

extern ServerOptions options;

static void exchange_keys(struct ssh *ssh) {
  char *proposal[PROPOSAL_MAX];
  int r;

  ssh_packet_set_rekey_limits(ssh, options.rekey_limit, options.rekey_interval);
  kex_proposal_populate_entries(ssh, proposal, options.kex_algorithms, options.ciphers,
                                options.macs, options.compression == COMP_NONE ? "none" : NULL,
                                options.hostkeyalgorithms);
  if ((r = kex_exchange_identification(ssh, -1, options.version_addendum)) != 0)
    sshpkt_fatal(ssh, r, "banner exchange");
  if ((r = kex_setup(ssh, proposal)) != 0)
    fatal_r(r, "kex_setup");
  kex_set_server_sig_algs(ssh, options.pubkey_accepted_algos);
  server_set_kex(ssh);
  ssh_dispatch_run_fatal(ssh, DISPATCH_BLOCK, &ssh->kex->done);
  kex_proposal_free_entries(proposal);
}

int main(void) {
  struct ssh *ssh;
  struct sshbuf *state, *message;
  int r;

  /* OpenSSL's configuration is a file, which there are none of to read here. */
  OPENSSL_init_crypto(OPENSSL_INIT_NO_LOAD_CONFIG, NULL);

  ssh = server_begin("SshLogin", &message);
  exchange_keys(ssh);
  do_authentication2(ssh);

  sshbuf_reset(message);
  if ((state = sshbuf_new()) == NULL)
    fatal("sshbuf_new failed");
  if ((r = ssh_packet_get_state(ssh, state)) != 0 || (r = sshbuf_put_stringb(message, state)) != 0)
    fatal_r(r, "ssh_packet_get_state");
  server_send(SSH_MESSAGE_STATE, message);
  exit(0);
}

void cleanup_exit(int code) { _exit(code); }
