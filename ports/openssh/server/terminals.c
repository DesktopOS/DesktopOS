/*
 * The terminals SshSession has SshServer start programs on: a second one over a session's own, for
 * a program the Open service starts, and a session's own, for the command of a client's `run`. See
 * services/ssh.md#a-second-terminal and services/ssh.md#run.
 */
/* OpenSSH's headers need those before them. */
/* clang-format off */
#include "includes.h"

#include <sys/types.h>

#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "xmalloc.h"
#include "sshbuf.h"
#include "ssherr.h"
#include "packet.h"
#include "channels.h"
#include "log.h"
#include "misc.h"
#include "hostfile.h"
#include "auth.h"
#include "session.h"

#include "second.h"
#include "server.h"
#include "../../../services/ssh/protocol.h"
/* clang-format on */

/* How often SshServer hears that the client sent something, in seconds. */
#define INPUT_INTERVAL 10

/* The most output of a second terminal kept for a client that is not taking it. */
#define OUTPUT_HELD (64 * 1024)

/* What a session running a command SshServer started is known by in place of a process, counting
 * down from here: more than any process ID, so that no signal meant for it reaches one. */
#define RUN_FIRST INT_MAX

/* A second terminal, and the descriptor the shell's output is read from, which the channel is
 * without meanwhile. */
struct over {
  struct second *second;
  int channel;
  uint32_t number;
  int shell;
};
static struct over overs[SESSION_SECONDS];

/* A client's `run`, with the ends of its terminal that are its own to close. */
struct run {
  TAILQ_ENTRY(run) entry;
  uint32_t number;
  int channel;
  int master;
  int slave;
};
static TAILQ_HEAD(, run) runs = TAILQ_HEAD_INITIALIZER(runs);

extern struct ssh *the_active_state;

static uint32_t last_number;

/* The channel with a terminal that the client last opened or typed at. */
static int used_last = -1;

static struct over *over_channel(int channel) {
  int at;

  for (at = 0; at < SESSION_SECONDS; at++)
    if (overs[at].second != NULL && overs[at].channel == channel)
      return &overs[at];
  return NULL;
}

static struct run *run_numbered(uint32_t number) {
  struct run *run;

  TAILQ_FOREACH(run, &runs, entry)
  if (run->number == number)
    return run;
  return NULL;
}

/* Answers SSH_MESSAGE_TERMINAL. */
static void say_opened(enum ssh_opened opened, struct over *over, const int *ends) {
  const char *type = NULL, *color = NULL;
  struct sshbuf *m;
  unsigned rows, columns;
  int r;

  if (over != NULL)
    (void)session_terminal(over->channel, &rows, &columns, &type, &color);
  if ((m = sshbuf_new()) == NULL)
    fatal_f("sshbuf_new failed");
  if ((r = sshbuf_put_u32(m, opened)) != 0 ||
      (r = sshbuf_put_u32(m, over == NULL ? 0 : over->number)) != 0 ||
      (r = sshbuf_put_cstring(m, type == NULL ? "" : type)) != 0 ||
      (r = sshbuf_put_cstring(m, color == NULL ? "" : color)) != 0)
    fatal_fr(r, "assemble");
  server_send_with(SSH_MESSAGE_OPENED, m, ends, ends == NULL ? 0 : 2);
  sshbuf_free(m);
}

/* Hangs up on a second terminal, and gives the client's back to the shell. */
static void close_over(struct ssh *ssh, struct over *over) {
  Channel *c = channel_lookup(ssh, over->channel);
  enum second_state state = second_now(over->second);
  int r;

  if (state == SECOND_SETTLING || state == SECOND_READY)
    say_opened(SSH_NO_TERMINAL, NULL, NULL);
  second_free(over->second);
  over->second = NULL;
  if (c == NULL) {
    close(over->shell);
    return;
  }
  c->rfd = over->shell;
  if (c->istate == CHAN_INPUT_OPEN && state != SECOND_READY && state != SECOND_SETTLING &&
      (r = sshbuf_put(c->input, second_returned(), strlen(second_returned()))) != 0)
    fatal_fr(r, "channel %d", c->self);
}

/* Opens a second terminal over the one the client last opened or typed at. The shell's output is
 * held back from here on. */
static void open_over(struct ssh *ssh) {
  unsigned rows, columns;
  const char *type, *color;
  struct over *over = NULL;
  Channel *c;
  int at;

  c = channel_lookup(ssh, used_last);
  if (c == NULL || c->type != SSH_CHANNEL_OPEN || c->istate != CHAN_INPUT_OPEN || c->rfd == -1 ||
      !session_terminal(c->self, &rows, &columns, &type, &color)) {
    say_opened(over_channel(used_last) != NULL ? SSH_IN_USE : SSH_NO_TERMINAL, NULL, NULL);
    return;
  }
  for (at = 0; at < SESSION_SECONDS && over == NULL; at++)
    if (overs[at].second == NULL)
      over = &overs[at];
  if (over == NULL) {
    say_opened(SSH_IN_USE, NULL, NULL);
    return;
  }
  if ((over->second = second_create(rows, columns, 1)) == NULL) {
    say_opened(SSH_NO_TERMINAL, NULL, NULL);
    return;
  }
  over->channel = c->self;
  over->number = ++last_number;
  over->shell = c->rfd;
  c->rfd = -1;
}

/* Moves on with a second terminal: its output to the client, and what it is to do next. */
static void serve_over(struct ssh *ssh, struct over *over) {
  Channel *c = channel_lookup(ssh, over->channel);
  char text[8 * 1024];
  size_t got, room;
  int ends[2], r;

  if (c == NULL || c->type != SSH_CHANNEL_OPEN || c->istate != CHAN_INPUT_OPEN) {
    close_over(ssh, over);
    return;
  }
  do {
    room = sshbuf_len(c->input) < OUTPUT_HELD ? sizeof(text) : 0;
    if ((got = second_output(over->second, text, room)) > 0 &&
        (r = sshbuf_put(c->input, text, got)) != 0)
      fatal_fr(r, "channel %d", c->self);
  } while (got > 0);

  switch (second_now(over->second)) {
  case SECOND_READY:
    if (second_ends(over->second, ends) == -1) {
      close_over(ssh, over);
      break;
    }
    say_opened(SSH_OPENED, over, ends);
    close(ends[0]);
    close(ends[1]);
    break;
  case SECOND_FAILED:
    say_opened(SSH_SILENT, NULL, NULL);
    close_over(ssh, over);
    break;
  case SECOND_ENDED:
    close_over(ssh, over);
    break;
  default:
    break;
  }
}

/* A program SshServer had started on a terminal, which `program` holds. */
static void take_program(struct sshbuf *m, int program) {
  struct run *run;
  uint32_t number;
  int at, r;

  if ((r = sshbuf_get_u32(m, &number)) != 0)
    fatal_fr(r, "parse");
  if (program == -1)
    return;
  for (at = 0; at < SESSION_SECONDS; at++)
    if (overs[at].second != NULL && overs[at].number == number)
      second_program(overs[at].second, program);
  if ((run = run_numbered(number)) != NULL && run->master != -1)
    terminal_program(run->master, program);
}

/* A client's `run` has ended, or could not be started, which `text` then says. */
static void end_run(struct ssh *ssh, struct sshbuf *m) {
  struct run *run;
  uint32_t number, status;
  size_t length;
  char *text;
  int r;

  if ((r = sshbuf_get_u32(m, &number)) != 0 || (r = sshbuf_get_u32(m, &status)) != 0 ||
      (r = sshbuf_get_cstring(m, &text, &length)) != 0)
    fatal_fr(r, "parse");
  if ((run = run_numbered(number)) != NULL) {
    if (length != 0 && write(run->slave, text, length) == -1)
      debug_f("write: %s", strerror(errno));
    close(run->slave);
    session_close_by_pid(ssh, RUN_FIRST - number, status);
    if (run->master != -1)
      close(run->master);
    TAILQ_REMOVE(&runs, run, entry);
    free(run);
  }
  free(text);
}

pid_t session_run(int channel, const char *command, int master, int slave) {
  const char *type = NULL, *color = NULL;
  struct sshbuf *m;
  struct run *run;
  unsigned rows, columns;
  int ends[2], r;

  if (terminal_ends(slave, ends) == -1) {
    close(master);
    close(slave);
    return -1;
  }
  run = xcalloc(1, sizeof(*run));
  run->number = ++last_number;
  run->channel = channel;
  run->master = master;
  run->slave = slave;
  TAILQ_INSERT_TAIL(&runs, run, entry);

  (void)session_terminal(channel, &rows, &columns, &type, &color);
  if ((m = sshbuf_new()) == NULL)
    fatal_f("sshbuf_new failed");
  if ((r = sshbuf_put_u32(m, run->number)) != 0 || (r = sshbuf_put_cstring(m, command)) != 0 ||
      (r = sshbuf_put_cstring(m, type == NULL ? "" : type)) != 0 ||
      (r = sshbuf_put_cstring(m, color == NULL ? "" : color)) != 0)
    fatal_fr(r, "assemble");
  server_send_with(SSH_MESSAGE_RUN, m, ends, 2);
  sshbuf_free(m);
  close(ends[0]);
  close(ends[1]);
  return RUN_FIRST - run->number;
}

/* A command given to ssh may ask for a second terminal before anything is typed. */
void session_started(int channel) { used_last = channel; }

void session_resized(int channel, unsigned rows, unsigned columns) {
  struct over *over = over_channel(channel);

  if (over != NULL)
    second_resize(over->second, rows, columns);
}

void session_released(int channel) {
  struct over *over = over_channel(channel);
  struct run *run;

  if (over != NULL)
    close_over(the_active_state, over);
  /* The program hears that its terminal is gone once nothing here holds the master's end. */
  TAILQ_FOREACH(run, &runs, entry) {
    if (run->channel == channel && run->master != -1) {
      close(run->master);
      run->master = -1;
    }
  }
}

/*
 * What the client typed, or sent a program or a forwarded port. SshServer keeps the computer awake
 * for a session in use, and cannot itself tell this from the rest of what a client sends.
 */
int session_input_data(int type, uint32_t sequence, struct ssh *ssh) {
  static time_t said;
  struct over *over = NULL;
  struct sshbuf *m;
  Channel *c = NULL;
  const u_char *packet;
  size_t length, before, added;
  time_t now = monotime();
  int r;

  if (said == 0 || now >= said + INPUT_INTERVAL) {
    said = now;
    if ((m = sshbuf_new()) == NULL)
      fatal_f("sshbuf_new failed");
    server_send(SSH_MESSAGE_INPUT, m);
    sshbuf_free(m);
  }

  /* The packet begins with the channel's number. */
  packet = sshpkt_ptr(ssh, &length);
  if (length >= 4 && (c = channel_lookup(ssh, PEEK_U32(packet))) != NULL) {
    if (c->isatty)
      used_last = c->self;
    over = over_channel(c->self);
  }
  if (over == NULL)
    return channel_input_data(type, sequence, ssh);

  /* What it adds for the shell is the second terminal's instead. */
  before = sshbuf_len(c->output);
  if ((r = channel_input_data(type, sequence, ssh)) != 0)
    return r;
  if ((added = sshbuf_len(c->output) - before) != 0) {
    second_input(over->second, sshbuf_ptr(c->output) + before, added);
    if ((r = sshbuf_consume_end(c->output, added)) != 0)
      fatal_fr(r, "channel %d", c->self);
    c->local_consumed += added;
  }
  return 0;
}

void session_prepare_wait(struct ssh *ssh, struct pollfd *waits, struct timespec *timeout) {
  Channel *c;
  int at, left, room;

  waits[0].fd = SSH_SERVER_DESCRIPTOR;
  waits[0].events = POLLIN;
  if (server_waiting())
    ptimeout_deadline_ms(timeout, 0);
  for (at = 0; at < SESSION_SECONDS; at++) {
    waits[1 + at].fd = -1;
    waits[1 + at].events = 0;
    if (overs[at].second == NULL)
      continue;
    /* While the client takes no more there is nothing to read for it. */
    c = channel_lookup(ssh, overs[at].channel);
    room = c == NULL || sshbuf_len(c->input) < OUTPUT_HELD;
    if (room)
      waits[1 + at].fd = second_descriptor(overs[at].second);
    waits[1 + at].events = POLLIN | (second_blocked(overs[at].second) ? POLLOUT : 0);
    if ((left = second_wait(overs[at].second, room)) != -1)
      ptimeout_deadline_ms(timeout, left);
  }
}

void session_after_wait(struct ssh *ssh, struct pollfd *waits) {
  struct sshbuf *m;
  int at, descriptor, type;

  if (server_waiting() || waits[0].revents != 0) {
    if ((m = sshbuf_new()) == NULL)
      fatal_f("sshbuf_new failed");
    while ((type = server_next(m, &descriptor)) != 0) {
      if (type == SSH_MESSAGE_TERMINAL)
        open_over(ssh);
      else if (type == SSH_MESSAGE_PROGRAM)
        take_program(m, descriptor);
      else if (type == SSH_MESSAGE_ENDED)
        end_run(ssh, m);
      else
        fatal_f("got message %d", type);
      if (descriptor != -1)
        close(descriptor);
    }
    sshbuf_free(m);
  }
  for (at = 0; at < SESSION_SECONDS; at++)
    if (overs[at].second != NULL)
      serve_over(ssh, &overs[at]);
}
