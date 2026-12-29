/*
 * What sshlogin.c and sshsession.c share: the calls to SshServer that take the place of OpenSSH's
 * calls to its monitor, and the server's fixed configuration. See ../README.md#the-server.
 */
#ifndef DESKTOP_OPENSSH_SERVER_H
#define DESKTOP_OPENSSH_SERVER_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

struct Channel;
struct passwd;
struct pollfd;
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

/* Sends SshServer a message, which this empties, and with it `count` descriptors. */
void server_send(int type, struct sshbuf *);
void server_send_with(int type, struct sshbuf *, const int *descriptors, size_t count);

/*
 * Takes the next message SshServer sent without being asked, and the descriptor with it, or -1.
 * Returns its type, or 0 when there is none now.
 */
int server_next(struct sshbuf *, int *descriptor);

/* Whether one was read already, while an answer was waited for. */
int server_waiting(void);

/* terminals.c's, which the server loop calls: what the client sends a channel, and before and after
 * each wait, in which it has SESSION_WAITS descriptors of its own. */
#define SESSION_SECONDS 8
#define SESSION_WAITS (1 + SESSION_SECONDS)
int session_input_data(int type, uint32_t sequence, struct ssh *);
void session_prepare_wait(struct ssh *, struct pollfd *, struct timespec *timeout);
void session_after_wait(struct ssh *, struct pollfd *);

/*
 * Has SshServer run `command`, what follows `run` in a client's, as itself on the terminal of the
 * session of channel `channel`, whose ends are `master` and `slave`, which this takes. Returns what
 * the session is to know it by in place of a process, or -1.
 */
pid_t session_run(int channel, const char *command, int master, int slave);

/* That a session has started on a terminal of the client's, that the terminal has another size, and
 * that the session has let go of it. */
void session_started(int channel);
void session_resized(int channel, unsigned rows, unsigned columns);
void session_released(int channel);

/* session.c's: what a client's terminal is, for a channel whose session has one. */
int session_terminal(int channel, unsigned *rows, unsigned *columns, const char **type,
                     const char **color);
int terminal_output(struct ssh *, struct Channel *, char *text, int length);

#endif
