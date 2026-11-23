/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Logins from the key agent for --netrc
 *   Desktop curl port
 **********************************************************/

/* libcurl's netrc lookup, falling back to the key agent's passwords: what the netrc file does not
 * answer, git-credential-desktop is asked, as Git asks it. Upstream's lookup is compiled from a
 * copy of lib/netrc.c with its entry point renamed (tools/curl-port.py). See ports/curl/README.md.
 */
#include "curl_setup.h"

#ifndef CURL_DISABLE_NETRC
#include "creds.h"
#include "curl_trc.h"
#include "netrc.h"
#include "peer.h"
#include "protocol.h"
#include "urldata.h"

#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

NETRCcode curl_port_netrc_scan(struct Curl_easy *data, struct store_netrc *store,
                               const char *hostname, const char *user, const char *netrcfile,
                               struct Curl_creds **pcreds);

/* The helper, which speaks Git's credential protocol over the key agent's passwords. */
#define HELPER "/Desktop/Tools/git-credential-desktop"

/* The most the helper's answer may be: a user name and a password, each on a line. */
#define LONGEST_ANSWER 8192

/* Asks the helper for the login to `host` as `user`, or as anyone for NULL, over `protocol`.
 * Answers with the credentials made from what it gave, or NULL if it gave nothing. */
static struct Curl_creds *ask_agent(const char *protocol, const char *host, const char *user) {
  int request[2], answer[2];
  posix_spawn_file_actions_t actions;
  char *arguments[] = {(char *)HELPER, (char *)"get", NULL};
  char buffer[LONGEST_ANSWER + 1];
  char *username = NULL, *password = NULL, *line, *next;
  size_t filled = 0;
  ssize_t got;
  pid_t child;
  int status = 0;
  struct Curl_creds *creds = NULL;
  FILE *writing;

  if (pipe(request))
    return NULL;
  if (pipe(answer)) {
    close(request[0]);
    close(request[1]);
    return NULL;
  }
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, request[0], STDIN_FILENO);
  posix_spawn_file_actions_adddup2(&actions, answer[1], STDOUT_FILENO);
  status = posix_spawn(&child, HELPER, &actions, NULL, arguments, environ);
  posix_spawn_file_actions_destroy(&actions);
  close(request[0]);
  close(answer[1]);
  if (status) {
    close(request[1]);
    close(answer[0]);
    return NULL;
  }

  writing = fdopen(request[1], "w");
  if (writing) {
    fprintf(writing, "protocol=%s\nhost=%s\n", protocol, host);
    if (user && *user)
      fprintf(writing, "username=%s\n", user);
    fprintf(writing, "\n");
    fclose(writing);
  } else
    close(request[1]);

  while (filled < LONGEST_ANSWER &&
         (got = read(answer[0], buffer + filled, LONGEST_ANSWER - filled)) > 0)
    filled += (size_t)got;
  close(answer[0]);
  waitpid(child, &status, 0);
  buffer[filled] = '\0';

  for (line = buffer; line && *line; line = next) {
    next = strchr(line, '\n');
    if (next)
      *next++ = '\0';
    if (!strncmp(line, "username=", 9))
      username = line + 9;
    else if (!strncmp(line, "password=", 9))
      password = line + 9;
  }
  if (username && password &&
      Curl_creds_create(username, password, NULL, NULL, NULL, CREDS_NETRC, &creds))
    creds = NULL;
  memset(buffer, 0, sizeof(buffer));
  return creds;
}

NETRCcode Curl_netrc_scan(struct Curl_easy *data, struct store_netrc *store, const char *hostname,
                          const char *user, const char *netrcfile, struct Curl_creds **pcreds) {
  const struct Curl_peer *origin = data->state.origin;
  char host[512];
  NETRCcode result = curl_port_netrc_scan(data, store, hostname, user, netrcfile, pcreds);

  /* A file named on the command line is the only place asked. */
  if ((result != NETRC_NO_MATCH && result != NETRC_FILE_MISSING) || netrcfile || !origin ||
      !origin->scheme)
    return result;

  /* Git names a host with its port unless the scheme's default is used, and keeps logins so. */
  if (origin->port && origin->port != origin->scheme->defport)
    curl_msnprintf(host, sizeof(host), origin->ipv6 ? "[%s]:%u" : "%s:%u", hostname,
                   (unsigned)origin->port);
  else
    curl_msnprintf(host, sizeof(host), origin->ipv6 ? "[%s]" : "%s", hostname);

  *pcreds = ask_agent(origin->scheme->name, host, user);
  if (!*pcreds)
    return result;
  CURL_TRC_M(data, "[NETRC] the key agent gave a login for %s", host);
  return NETRC_OK;
}
#endif
