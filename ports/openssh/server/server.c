/*
 * What sshd's unprivileged processes ask of its monitor, asked of SshServer instead, and the
 * server's configuration. See ../README.md#the-server.
 *
 * The functions named mm_ are those OpenSSH's own sources call (monitor_wrap.h); the messages are
 * services/ssh/protocol.h's.
 */
/* OpenSSH's headers need those before them. */
/* clang-format off */
#include "includes.h"

#include <sys/types.h>
#include <sys/socket.h>

#include <errno.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "xmalloc.h"
#include "ssh.h"
#include "ssh2.h"
#include "sshbuf.h"
#include "sshkey.h"
#include "ssherr.h"
#include "packet.h"
#include "kex.h"
#include "log.h"
#include "misc.h"
#include "atomicio.h"
#include "servconf.h"
#include "hostfile.h"
#include "auth.h"
#include "auth-options.h"
#include "channels.h"
#include "monitor.h"
#include "monitor_wrap.h"
#include "serverloop.h"

#include "server.h"
#include "../../../services/ssh/protocol.h"
/* clang-format on */

/* sshd's configuration, in its own language: who may log in is SshServer's to say, and nothing here
 * is read from a file. The key exchanges with groups of the server's choosing need a file of them.
 */
static const char kConfiguration[] = "HostKey this-computer\n"
                                     "HostKeyAlgorithms ssh-ed25519\n"
                                     "KexAlgorithms -diffie-hellman-group-exchange-*\n"
                                     "PubkeyAuthentication yes\n"
                                     "PasswordAuthentication no\n"
                                     "KbdInteractiveAuthentication no\n"
                                     "HostbasedAuthentication no\n"
                                     "AuthorizedKeysFile none\n"
                                     "AllowAgentForwarding no\n"
                                     "AllowTcpForwarding yes\n"
                                     "AllowStreamLocalForwarding yes\n"
                                     "GatewayPorts no\n"
                                     "Subsystem sftp " _PATH_SFTP_SERVER "\n"
                                     "PermitTunnel no\n"
                                     "PermitUserRC no\n"
                                     "PermitUserEnvironment no\n"
                                     "PrintMotd no\n"
                                     "UseDNS no\n"
                                     "X11Forwarding no\n"
                                     "AcceptEnv LANG LC_* TERM COLORTERM\n";

/* What sshd.c and sshd-session.c define for the rest of the server. */
ServerOptions options;
struct include_list includes = TAILQ_HEAD_INITIALIZER(includes);
Authctxt *the_authctxt = NULL;
struct ssh *the_active_state;
struct sshauthopt *auth_opts = NULL;
struct sshbuf *loginmsg;
struct monitor *pmonitor = NULL;
int debug_flag = 0;
int auth_sock = -1;
int privsep_is_preauth = 1;
struct passwd *privsep_pw = NULL;
u_int utmp_len = HOST_NAME_MAX + 1;

/* This computer's public key. SshServer has the key agent sign with the private one. */
static struct sshkey *host_key;

/* A message SshServer sent without being asked, read while an answer was waited for. */
struct unasked {
  TAILQ_ENTRY(unasked) entry;
  struct sshbuf *content;
  int type;
  int descriptor;
};
static TAILQ_HEAD(, unasked) unasked = TAILQ_HEAD_INITIALIZER(unasked);

void server_send(int type, struct sshbuf *m) { server_send_with(type, m, NULL, 0); }

/* Sends the first bytes of `whole` with the descriptors, and returns how many went. */
static size_t send_descriptors(struct sshbuf *whole, const int *descriptors, size_t count) {
  union {
    struct cmsghdr header;
    char bytes[CMSG_SPACE(2 * sizeof(int))];
  } control;
  struct iovec bytes = {sshbuf_mutable_ptr(whole), sshbuf_len(whole)};
  struct msghdr message = {0};
  struct cmsghdr *header;
  ssize_t sent;

  if (count > 2)
    fatal_f("%zu descriptors", count);
  memset(&control, 0, sizeof(control));
  message.msg_iov = &bytes;
  message.msg_iovlen = 1;
  message.msg_control = control.bytes;
  message.msg_controllen = CMSG_SPACE(count * sizeof(int));
  header = CMSG_FIRSTHDR(&message);
  header->cmsg_level = SOL_SOCKET;
  header->cmsg_type = SCM_RIGHTS;
  header->cmsg_len = CMSG_LEN(count * sizeof(int));
  memcpy(CMSG_DATA(header), descriptors, count * sizeof(int));
  while ((sent = sendmsg(SSH_SERVER_DESCRIPTOR, &message, 0)) == -1 && errno == EINTR)
    ;
  if (sent <= 0)
    _exit(255);
  return sent;
}

void server_send_with(int type, struct sshbuf *m, const int *descriptors, size_t count) {
  struct sshbuf *whole;
  int r;

  if ((whole = sshbuf_new()) == NULL)
    fatal_f("sshbuf_new failed");
  if ((r = sshbuf_put_u32(whole, sshbuf_len(m) + 1)) != 0 ||
      (r = sshbuf_put_u8(whole, type)) != 0 || (r = sshbuf_putb(whole, m)) != 0)
    fatal_fr(r, "assemble");
  if (count != 0 && (r = sshbuf_consume(whole, send_descriptors(whole, descriptors, count))) != 0)
    fatal_fr(r, "consume");
  /* Without the server there is nobody to serve, and no log to say so in. */
  if (atomicio(vwrite, SSH_SERVER_DESCRIPTOR, sshbuf_mutable_ptr(whole), sshbuf_len(whole)) !=
      sshbuf_len(whole))
    _exit(255);
  sshbuf_free(whole);
  sshbuf_reset(m);
}

/* Reads the server's next message into `m`, and what descriptor it carries, and returns its type.
 */
static int read_message(struct sshbuf *m, int *descriptor) {
  union {
    struct cmsghdr header;
    char bytes[CMSG_SPACE(sizeof(int))];
  } control;
  u_char length[4], *p, got;
  struct iovec bytes = {length, sizeof(length)};
  struct msghdr message = {0};
  struct cmsghdr *header;
  ssize_t first;
  u_int size;
  int r;

  message.msg_iov = &bytes;
  message.msg_iovlen = 1;
  message.msg_control = control.bytes;
  message.msg_controllen = sizeof(control.bytes);
  while ((first = recvmsg(SSH_SERVER_DESCRIPTOR, &message, MSG_CMSG_CLOEXEC)) == -1 &&
         errno == EINTR)
    ;
  if (first <= 0 || atomicio(read, SSH_SERVER_DESCRIPTOR, length + first, sizeof(length) - first) !=
                        sizeof(length) - first)
    _exit(255);
  *descriptor = -1;
  if ((header = CMSG_FIRSTHDR(&message)) != NULL && header->cmsg_level == SOL_SOCKET &&
      header->cmsg_type == SCM_RIGHTS && header->cmsg_len == CMSG_LEN(sizeof(int)))
    memcpy(descriptor, CMSG_DATA(header), sizeof(int));

  size = PEEK_U32(length);
  if (size < 1 || size > SSH_LONGEST_MESSAGE)
    fatal_f("bad length %u", size);
  sshbuf_reset(m);
  if ((r = sshbuf_reserve(m, size, &p)) != 0)
    fatal_fr(r, "reserve");
  if (atomicio(read, SSH_SERVER_DESCRIPTOR, p, size) != size)
    _exit(255);
  if ((r = sshbuf_get_u8(m, &got)) != 0)
    fatal_fr(r, "parse");
  return got;
}

/* Reads the server's next message into `m`, which has to be of `type` but for those it sends
 * without being asked. */
static void server_receive(int type, struct sshbuf *m) {
  struct unasked *early;
  int got, r, descriptor;

  while ((got = read_message(m, &descriptor)) != type) {
    if (got != SSH_MESSAGE_TERMINAL && got != SSH_MESSAGE_PROGRAM && got != SSH_MESSAGE_ENDED)
      fatal_f("got message %d, expected %d", got, type);
    early = xcalloc(1, sizeof(*early));
    if ((early->content = sshbuf_new()) == NULL)
      fatal_f("sshbuf_new failed");
    if ((r = sshbuf_putb(early->content, m)) != 0)
      fatal_fr(r, "assemble");
    early->type = got;
    early->descriptor = descriptor;
    TAILQ_INSERT_TAIL(&unasked, early, entry);
  }
  if (descriptor != -1)
    close(descriptor);
}

int server_waiting(void) { return !TAILQ_EMPTY(&unasked); }

int server_next(struct sshbuf *m, int *descriptor) {
  struct pollfd ready = {SSH_SERVER_DESCRIPTOR, POLLIN, 0};
  struct unasked *early;
  int r, type;

  if ((early = TAILQ_FIRST(&unasked)) != NULL) {
    TAILQ_REMOVE(&unasked, early, entry);
    sshbuf_reset(m);
    if ((r = sshbuf_putb(m, early->content)) != 0)
      fatal_fr(r, "assemble");
    type = early->type;
    *descriptor = early->descriptor;
    sshbuf_free(early->content);
    free(early);
    return type;
  }
  return poll(&ready, 1, 0) > 0 ? read_message(m, descriptor) : 0;
}

/* What the server answers to the message `m` about a key: an enum ssh_answer. */
static int server_agrees(int type, struct sshbuf *m) {
  u_char answer;
  int r;

  server_send(type, m);
  server_receive(SSH_MESSAGE_ANSWER, m);
  if ((r = sshbuf_get_u8(m, &answer)) != 0)
    fatal_fr(r, "parse");
  return answer;
}

static void log_to_server(LogLevel level, int forced, const char *text, void *context) {
  static int sending;
  struct sshbuf *m;

  /* Whatever goes wrong here has nowhere to be said. */
  if (sending)
    return;
  sending = 1;
  if ((m = sshbuf_new()) == NULL || sshbuf_put_u32(m, level) != 0 ||
      sshbuf_put_cstring(m, text) != 0)
    _exit(255);
  server_send(SSH_MESSAGE_LOG, m);
  sshbuf_free(m);
  sending = 0;
}

struct sshkey *get_hostkey_public_by_type(int type, int nid, struct ssh *ssh) {
  return host_key->type == type ? host_key : NULL;
}

struct sshkey *get_hostkey_private_by_type(int type, int nid, struct ssh *ssh) { return NULL; }

struct sshkey *get_hostkey_by_index(int index) { return NULL; }

struct sshkey *get_hostkey_public_by_index(int index, struct ssh *ssh) {
  return index == 0 ? host_key : NULL;
}

int get_hostkey_index(struct sshkey *key, int compare, struct ssh *ssh) {
  return key == host_key || (compare && sshkey_equal(key, host_key)) ? 0 : -1;
}

int sshd_hostkey_sign(struct ssh *ssh, struct sshkey *privkey, struct sshkey *pubkey,
                      u_char **signature, size_t *slenp, const u_char *data, size_t dlen,
                      const char *alg) {
  return mm_sshkey_sign(ssh, pubkey, signature, slenp, data, dlen, alg, NULL, NULL, ssh->compat);
}

int mm_sshkey_sign(struct ssh *ssh, struct sshkey *key, u_char **sigp, size_t *lenp,
                   const u_char *data, size_t datalen, const char *hostkey_alg,
                   const char *sk_provider, const char *sk_pin, u_int compat) {
  struct sshbuf *m;
  int r;

  if ((m = sshbuf_new()) == NULL)
    fatal_f("sshbuf_new failed");
  if ((r = sshbuf_put_string(m, data, datalen)) != 0)
    fatal_fr(r, "assemble");
  server_send(SSH_MESSAGE_SIGN, m);
  server_receive(SSH_MESSAGE_SIGNED, m);
  if ((r = sshbuf_get_string(m, sigp, lenp)) != 0)
    fatal_fr(r, "parse");
  sshbuf_free(m);
  return 0;
}

int mm_user_key_allowed(struct ssh *ssh, struct passwd *pw, struct sshkey *key,
                        int pubkey_auth_attempt, struct sshauthopt **authoptp) {
  struct sshbuf *m;
  int r, allowed;

  if (authoptp != NULL)
    *authoptp = NULL;
  if ((m = sshbuf_new()) == NULL)
    fatal_f("sshbuf_new failed");
  if ((r = sshkey_puts(key, m)) != 0)
    fatal_fr(r, "assemble");
  allowed = server_agrees(SSH_MESSAGE_KEY, m);
  sshbuf_free(m);
  /* The client has signed, and hears nothing more until the person has answered. */
  if (allowed == SSH_ASKS && pubkey_auth_attempt &&
      ((r = sshpkt_start(ssh, SSH2_MSG_USERAUTH_BANNER)) != 0 ||
       (r = sshpkt_put_cstring(ssh, "Allow this login on that computer's screen.\r\n")) != 0 ||
       (r = sshpkt_put_cstring(ssh, "")) != 0 || (r = sshpkt_send(ssh)) != 0 ||
       (r = ssh_packet_write_wait(ssh)) != 0))
    sshpkt_fatal(ssh, r, "banner");
  if (allowed && authoptp != NULL && (*authoptp = sshauthopt_new_with_keys_defaults()) == NULL)
    fatal_f("sshauthopt_new_with_keys_defaults failed");
  return allowed != SSH_REFUSED;
}

/*
 * SshServer requires that a security key's holder touched it, so nothing here says whether they
 * did.
 */
int mm_sshkey_verify(const struct sshkey *key, const u_char *sig, size_t siglen, const u_char *data,
                     size_t datalen, const char *sigalg, u_int compat,
                     struct sshkey_sig_details **sig_detailsp) {
  struct sshbuf *m;
  int r, verified;

  if (sig_detailsp != NULL)
    *sig_detailsp = NULL;
  if ((m = sshbuf_new()) == NULL)
    fatal_f("sshbuf_new failed");
  if ((r = sshkey_puts(key, m)) != 0 || (r = sshbuf_put_string(m, sig, siglen)) != 0 ||
      (r = sshbuf_put_string(m, data, datalen)) != 0 ||
      (r = sshbuf_put_cstring(m, sigalg == NULL ? "" : sigalg)) != 0)
    fatal_fr(r, "assemble");
  verified = server_agrees(SSH_MESSAGE_VERIFY, m);
  sshbuf_free(m);
  return verified == SSH_AGREED ? 0 : SSH_ERR_SIGNATURE_INVALID;
}

/* The computer has one user, whatever name a client asks for. */
struct passwd *mm_getpwnamallow(struct ssh *ssh, const char *username) {
  struct passwd *pw = xcalloc(1, sizeof(*pw));

  pw->pw_name = xstrdup(username);
  pw->pw_passwd = xstrdup("*");
  pw->pw_gecos = xstrdup("");
  pw->pw_uid = getuid();
  pw->pw_gid = getgid();
  pw->pw_dir = xstrdup("/Home");
  pw->pw_shell = xstrdup(_PATH_BSHELL);
  return pw;
}

/* What the monitor is told or asked that SshServer has no use for. */
void mm_sshkey_setcompat(struct ssh *ssh) {}

void mm_inform_authserv(char *service, char *style) {}

char *mm_auth2_read_banner(void) { return NULL; }

int mm_is_monitor(void) { return 0; }

/* The configuration has no channel time out and limits no port that may be forwarded to. */
void server_process_channel_timeouts(struct ssh *ssh) {}

void server_process_permitopen(struct ssh *ssh) {}

/* The ways to log in that the configuration turns off, which the table of methods still names. */
int mm_auth_password(struct ssh *ssh, char *password) { return 0; }

int mm_hostbased_key_allowed(struct ssh *ssh, struct passwd *pw, const char *user, const char *host,
                             struct sshkey *key) {
  return 0;
}

DH *mm_choose_dh(int min, int nbits, int max) { return NULL; }

void server_set_kex(struct ssh *ssh) {
  struct kex *kex = ssh->kex;

  kex->kex[KEX_DH_GRP14_SHA1] = kex_gen_server;
  kex->kex[KEX_DH_GRP14_SHA256] = kex_gen_server;
  kex->kex[KEX_DH_GRP16_SHA512] = kex_gen_server;
  kex->kex[KEX_DH_GRP18_SHA512] = kex_gen_server;
  kex->kex[KEX_ECDH_SHA2] = kex_gen_server;
  kex->kex[KEX_KEM_MLKEM768ECDH_SHA256] = kex_gen_server;
  kex->kex[KEX_C25519_SHA256] = kex_gen_server;
  kex->kex[KEX_KEM_SNTRUP761X25519_SHA512] = kex_gen_server;
  kex->kex[KEX_KEM_MLKEM768X25519_SHA256] = kex_gen_server;
  kex->load_host_public_key = &get_hostkey_public_by_type;
  kex->load_host_private_key = &get_hostkey_private_by_type;
  kex->host_key_index = &get_hostkey_index;
  kex->sign = sshd_hostkey_sign;
}

struct ssh *server_begin(const char *name, struct sshbuf **startp) {
  struct ssh *ssh;
  struct sshbuf *configuration, *start;
  char *remote, *local;
  u_int remote_port, local_port;
  int connection, r;

  __progname = xstrdup(name);
  log_init(__progname, SYSLOG_LEVEL_INFO, SYSLOG_FACILITY_AUTH, 1);
  set_log_handler(log_to_server, NULL);
  seed_rng();

  if ((configuration = sshbuf_from(kConfiguration, sizeof(kConfiguration) - 1)) == NULL ||
      (start = sshbuf_new()) == NULL)
    fatal_f("sshbuf_new failed");
  initialize_server_options(&options);
  parse_server_config(&options, name, configuration, &includes, NULL, 0);
  fill_default_server_options(&options);
  sshbuf_free(configuration);

  server_receive(SSH_MESSAGE_START, start);
  if ((r = sshkey_froms(start, &host_key)) != 0 ||
      (r = sshbuf_get_cstring(start, &remote, NULL)) != 0 ||
      (r = sshbuf_get_u32(start, &remote_port)) != 0 ||
      (r = sshbuf_get_cstring(start, &local, NULL)) != 0 ||
      (r = sshbuf_get_u32(start, &local_port)) != 0)
    fatal_fr(r, "parse");

  if ((connection = dup(SSH_CONNECTION_DESCRIPTOR)) == -1)
    fatal_f("dup: %s", strerror(errno));
  if ((ssh = ssh_packet_set_connection(NULL, connection, connection)) == NULL)
    fatal_f("ssh_packet_set_connection failed");
  the_active_state = ssh;
  ssh_packet_set_server(ssh);

  /* The connection is a local socket to SshServer, which says who is at its other end. */
  ssh->remote_ipaddr = remote;
  ssh->remote_port = remote_port;
  ssh->local_ipaddr = local;
  ssh->local_port = local_port;

  ssh_signal(SIGPIPE, SIG_IGN);
  channel_init_channels(ssh);
  channel_set_af(ssh, options.address_family);
  ssh_packet_set_nonblocking(ssh);

  the_authctxt = xcalloc(1, sizeof(*the_authctxt));
  ssh->authctxt = the_authctxt;
  if ((auth_opts = sshauthopt_new_with_keys_defaults()) == NULL ||
      (loginmsg = sshbuf_new()) == NULL)
    fatal_f("allocation failed");
  auth_debug_reset();

  *startp = start;
  return ssh;
}
