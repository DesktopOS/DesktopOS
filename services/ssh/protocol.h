/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Between the SSH server and the programs that speak SSH
 *   SSH Server
 **********************************************************/
#ifndef DESKTOP_SSH_PROTOCOL_H
#define DESKTOP_SSH_PROTOCOL_H

/* What SshServer says to SshLogin and SshSession and they to it, over a local socket beside the one
 * the client's bytes come over. Plain C, since they are built from OpenSSH's sources. See
 * services/ssh.md#the-programs.
 *
 * Each message is a 32-bit length, then a byte naming it and what follows it, in SSH's own
 * encoding: 32-bit numbers most significant byte first, and strings after their length. The
 * descriptors some carry come with the message's first byte. */

/* The descriptors each is started with. */
#define SSH_CONNECTION_DESCRIPTOR 0
#define SSH_SERVER_DESCRIPTOR 3

/* The longest message. What one connection's state holds is the longest there is: what was read
 * from the client and not handled yet, and what was not sent to it yet. */
#define SSH_LONGEST_MESSAGE (4 * 1024 * 1024)

enum ssh_message {
  /* The first to either: this computer's public key, as SSH sends keys, the client's address and
   * port, and this computer's, as text and a number each. To SshSession, then the user name the
   * client gave and what SshLogin sent as SSH_MESSAGE_STATE. */
  SSH_MESSAGE_START = 1,

  /* A signature by this computer's key of the hash the key exchange came to, and the answer, the
   * signature as SSH sends it. */
  SSH_MESSAGE_SIGN = 2,
  SSH_MESSAGE_SIGNED = 3,

  /* From SshLogin. Whether a public key may log in, and whether a signature shows that the client
   * holds it: the key, the signature, what it signs and its algorithm. Each is answered with a
   * byte, an enum ssh_answer. */
  SSH_MESSAGE_KEY = 4,
  SSH_MESSAGE_VERIFY = 5,
  SSH_MESSAGE_ANSWER = 6,

  /* From SshLogin, the last it says: the connection's keys and counters, for SshSession to go on
   * with. */
  SSH_MESSAGE_STATE = 7,

  /* From either, for the log: OpenSSH's level and the text. */
  SSH_MESSAGE_LOG = 8,

  /* From SshSession: the client typed or sent something. Said at most once in ten seconds. */
  SSH_MESSAGE_INPUT = 9,

  /* To SshSession: open a second terminal over the one the client last typed at. Not said again
   * until it has answered with SSH_MESSAGE_OPENED: an enum ssh_opened, a number SshSession knows
   * the terminal by, and TERM and COLORTERM as the client has them. With SSH_OPENED it carries two
   * descriptors holding the end programs have, its pages and its event. */
  SSH_MESSAGE_TERMINAL = 10,
  SSH_MESSAGE_OPENED = 11,

  /* To SshSession: a terminal's number, with a descriptor holding the program that has it, which is
   * told of Ctrl-C, of the terminal's size and of its going away. */
  SSH_MESSAGE_PROGRAM = 12,

  /* From SshSession: run a command as itself on a session's terminal: a number as above, the
   * command, TERM and COLORTERM, with the descriptors above. It is answered once the command has
   * ended or could not be started: the number, its status as waitpid gives one, and what to say of
   * it. */
  SSH_MESSAGE_RUN = 13,
  SSH_MESSAGE_ENDED = 14,
};

/* What is said of a key: that it may not log in, that it may, and of SSH_MESSAGE_KEY alone, that it
 * may once the person at the computer agrees, who is asked when the client has shown it holds it.
 */
enum ssh_answer { SSH_REFUSED = 0, SSH_AGREED = 1, SSH_ASKS = 2 };

/* What became of a second terminal: there is one, the client has no terminal to have one over, that
 * already has one, or it answered nothing. */
enum ssh_opened { SSH_OPENED = 0, SSH_NO_TERMINAL = 1, SSH_IN_USE = 2, SSH_SILENT = 3 };

#endif
