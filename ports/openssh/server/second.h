/*
 * A second terminal over one a session has: what terminals.c passes the client's typing to, and its
 * output from, in place of the shell's while a program the Open service started has it. Plain C,
 * for OpenSSH's side. See services/ssh.md#a-second-terminal.
 */
#ifndef DESKTOP_OPENSSH_SECOND_H
#define DESKTOP_OPENSSH_SECOND_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct second;

/* What a second terminal is doing. */
enum second_state {
  /* Waiting for the client's terminal to have answered what the shell asked it. */
  SECOND_SETTLING,

  /* It has not answered, and nothing can be started. */
  SECOND_FAILED,

  /* A program may have it now. second_ends gives what it is started on. */
  SECOND_READY,
  SECOND_OPEN,

  /* Every program that had it is gone. */
  SECOND_ENDED,
};

/*
 * A terminal of `rows` by `columns`. With `settle`, the client's terminal had another program
 * first, and is waited for. NULL if there can be none.
 */
struct second *second_create(unsigned rows, unsigned columns, int settle);

/* Hangs up on what has it. */
void second_free(struct second *);

enum second_state second_now(const struct second *);

/*
 * Two descriptors holding the end programs have, its pages and its event, to be sent to SshServer
 * and closed. Returns 0, or -1.
 */
int second_ends(struct second *, int ends[2]);

/* The program told of Ctrl-C, the terminal's size and its going away: a descriptor holding it. */
void second_program(struct second *, int program);

void second_resize(struct second *, unsigned rows, unsigned columns);

/* What the client sent. Takes all of it, and drops it where it was not meant for the program. */
void second_input(struct second *, const void *bytes, size_t count);

/* Takes up to `count` bytes for the client's terminal, and moves on what waits for a time. */
size_t second_output(struct second *, void *into, size_t count);

/*
 * What to wait for: a descriptor that is readable when there is output, how many milliseconds until
 * second_output is to be called whatever else happens, or -1, given whether the client's terminal
 * can be sent more, and whether typing waits for room, when the descriptor is waited on for writing
 * too.
 */
int second_descriptor(const struct second *);
int second_wait(const struct second *, int room);
int second_blocked(const struct second *);

/* What puts the client's terminal back once the program is gone. */
const char *second_returned(void);

/*
 * As second_ends and second_program, for a session's own terminal, from openpty: descriptors
 * holding the end `slave` is, and the program `master` tells of Ctrl-C, its size and its going
 * away.
 */
int terminal_ends(int slave, int ends[2]);
void terminal_program(int master, int program);

#ifdef __cplusplus
}
#endif

#endif
