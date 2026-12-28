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
 * encoding: 32-bit numbers most significant byte first, and strings after their length. */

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
   * byte, nonzero for yes. */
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
};

#endif
