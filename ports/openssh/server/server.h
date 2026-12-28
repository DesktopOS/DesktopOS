/*
 * What sshlogin.c and sshsession.c share: the calls to SshServer that take the place of OpenSSH's
 * calls to its monitor, and the server's fixed configuration. See ../README.md#the-server.
 */
#ifndef DESKTOP_OPENSSH_SERVER_H
#define DESKTOP_OPENSSH_SERVER_H

struct ssh;
struct sshbuf;

/*
 * Prepares either program: the log, the configuration, and SshServer's first message, which is
 * left at what follows the addresses. Returns the connection to the client, with nothing read from
 * it, set up as sshd sets one up.
 */
struct ssh *server_begin(const char *name, struct sshbuf **start);

/* The key exchanges the server takes part in, for a new connection and one being taken over. */
void server_set_kex(struct ssh *);

/* Sends SshServer a message, which this empties. */
void server_send(int type, struct sshbuf *);

/* sshsession.c's: has the server loop take what the client sends a channel. */
int session_input_data(int type, uint32_t sequence, struct ssh *);

#endif
