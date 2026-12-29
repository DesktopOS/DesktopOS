#!/usr/bin/env python3
"""Resolve OpenSSH's upstream source lists and rewrite the sources that fork.

    openssh-port.py SOURCE --sources PART   C files, one per line: compat, libssh, server, or a
                                            program (ssh, scp, sftp, ssh-add, ssh-keygen,
                                            ssh-keyscan, sftp-server)
    openssh-port.py SOURCE --version        the release, such as 10.5p1
    openssh-port.py SOURCE OUTPUT...        write scp.c, sftp.c and session.c, starting programs
                                            with posix_spawn, and serverloop.c, whose input
                                            SshSession sees first

The lists come from Makefile.in and openbsd-compat/Makefile.in, which upstream's configure turns
into its Makefiles. A program's list leaves out the files written here. See
ports/openssh/README.md.
"""

from __future__ import annotations

import argparse
import re
from pathlib import Path

PROGRAMS = {
    "ssh": "SSHOBJS",
    "scp": "SCP_OBJS",
    "sftp": "SFTP_OBJS",
    "ssh-add": "SSHADD_OBJS",
    "ssh-keygen": "SSHKEYGEN_OBJS",
    "ssh-keyscan": "SSHKEYSCAN_OBJS",
    "sftp-server": "SFTPSERVER_OBJS",
    # What SshLogin and SshSession are made of.
    "server": "SSHD_SESSION_OBJS",
}

# Written by this script, or replaced by a file in ports/openssh, rather than compiled from upstream.
REWRITTEN = {"scp.c", "sftp.c", "session.c", "serverloop.c", "getrrsetbyname.c"}

# Only sshd's: password hashing over crypt(), which the C library lacks, and what uses it, its main
# program, and its monitor with the calls to it, which ports/openssh/server and SshServer replace.
SERVER_ONLY = {"xcrypt.c", "auth-passwd.c", "sshd-session.c", "monitor.c", "monitor_wrap.c"}


def variables(path: Path) -> dict[str, list[str]]:
    text = path.read_text().replace("\\\n", " ")
    found: dict[str, list[str]] = {}
    for match in re.finditer(r"^([A-Z0-9_]+)\s*=\s*(.*)$", text, re.MULTILINE):
        words: list[str] = []
        for word in match[2].split():
            reference = re.fullmatch(r"\$[({]([A-Z0-9_]+)[)}]", word)
            words += found.get(reference[1], []) if reference else [word]
        found[match[1]] = words
    return found


def sources(root: Path, part: str) -> list[Path]:
    if part == "compat":
        lists = variables(root / "openbsd-compat/Makefile.in")
        names = lists["OPENBSD"] + lists["COMPAT"] + lists["PORTS"]
        base = root / "openbsd-compat"
    else:
        lists = variables(root / "Makefile.in")
        names = lists["LIBSSH_OBJS"] if part == "libssh" else lists[PROGRAMS[part]]
        base = root
    paths = []
    for name in dict.fromkeys(names):
        source = name.removesuffix(".o") + ".c"
        if source in REWRITTEN | SERVER_ONLY:
            continue
        path = (base / source).resolve()
        if not path.is_file():
            raise SystemExit(f"openssh-port: {path} is missing; initialize external/openssh")
        paths.append(path)
    return paths


def replace_function(source: str, signature: str, replacement: str) -> str:
    start = source.find(signature)
    if start < 0 or source.count(signature) != 1:
        raise SystemExit(f"openssh-port: could not find {signature!r} exactly once")
    opening = source.find("\n{", start)
    depth = 0
    for index in range(opening + 1, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[:start] + replacement.strip("\n") + source[index + 1 :]
    raise SystemExit(f"openssh-port: unterminated body for {signature!r}")


def add_include(source: str) -> str:
    anchor = '#include "includes.h"\n'
    if anchor not in source:
        raise SystemExit("openssh-port: no includes.h to add <spawn.h> after")
    return source.replace(anchor, anchor + "\n#include <spawn.h>\n", 1)


# Both start ssh on a pair of pipes, and both did it by forking, rearranging descriptors in the
# child and executing ssh. Here the arguments are built first and posix_spawnp is given the two
# pipe ends, which the C library hands the child as its standard input and output.
# Indented with spaces rather than upstream's tabs, which the compiler does not mind.
SCP_DO_CMD = r"""
do_cmd(char *program, char *host, char *remuser, int port, int subsystem,
    char *cmd, int *fdin, int *fdout, pid_t *pid)
{
    int pin[2], pout[2], r;
    u_int i;
    arglist command;
    posix_spawn_file_actions_t actions;

    if (verbose_mode)
        fmprintf(stderr,
            "Executing: program %s host %s, user %s, command %s\n",
            program, host,
            remuser ? remuser : "(unspecified)", cmd);

    if (port == -1)
        port = sshport;

    if (pipe(pin) == -1 || pipe(pout) == -1)
        fatal("pipe: %s", strerror(errno));

    ssh_signal(SIGTSTP, suspchild);
    ssh_signal(SIGTTIN, suspchild);
    ssh_signal(SIGTTOU, suspchild);

    /* The child's arguments, a copy, since the global list is reused for the next command. */
    memset(&command, '\0', sizeof(command));
    for (i = 0; i < args.num; i++)
        addargs(&command, "%s", args.list[i]);
    replacearg(&command, 0, "%s", program);
    if (port != -1) {
        addargs(&command, "-p");
        addargs(&command, "%d", port);
    }
    if (remuser != NULL) {
        addargs(&command, "-l");
        addargs(&command, "%s", remuser);
    }
    if (subsystem)
        addargs(&command, "-s");
    addargs(&command, "--");
    addargs(&command, "%s", host);
    addargs(&command, "%s", cmd);

    if ((r = posix_spawn_file_actions_init(&actions)) != 0 ||
        (r = posix_spawn_file_actions_adddup2(&actions, pin[0],
        STDIN_FILENO)) != 0 ||
        (r = posix_spawn_file_actions_adddup2(&actions, pout[1],
        STDOUT_FILENO)) != 0)
        fatal("posix_spawn_file_actions: %s", strerror(r));
    r = posix_spawnp(pid, program, &actions, NULL, command.list, environ);
    posix_spawn_file_actions_destroy(&actions);
    freeargs(&command);
    if (r != 0)
        fatal("%s: %s", program, strerror(r));

    close(pin[0]);
    close(pout[1]);
    *fdout = pin[1];
    *fdin = pout[0];
    ssh_signal(SIGTERM, killchild);
    ssh_signal(SIGINT, killchild);
    ssh_signal(SIGHUP, killchild);
    return 0;
}
"""

SFTP_CONNECT = r"""
connect_to_server(char *path, char **args, int *in, int *out)
{
    int c_in, c_out, r;
    int pin[2], pout[2];
    pid_t started;
    posix_spawn_file_actions_t actions;

    if ((pipe(pin) == -1) || (pipe(pout) == -1))
        fatal("pipe: %s", strerror(errno));
    *in = pin[0];
    *out = pout[1];
    c_in = pout[0];
    c_out = pin[1];
    FD_CLOSEONEXEC(*in);
    FD_CLOSEONEXEC(*out);

    if ((r = posix_spawn_file_actions_init(&actions)) != 0 ||
        (r = posix_spawn_file_actions_adddup2(&actions, c_in,
        STDIN_FILENO)) != 0 ||
        (r = posix_spawn_file_actions_adddup2(&actions, c_out,
        STDOUT_FILENO)) != 0)
        fatal("posix_spawn_file_actions: %s", strerror(r));
    r = posix_spawnp(&started, path, &actions, NULL, args, environ);
    posix_spawn_file_actions_destroy(&actions);
    if (r != 0)
        fatal("exec: %s: %s", path, strerror(r));
    sshpid = started;

    ssh_signal(SIGTERM, killchild);
    ssh_signal(SIGINT, killchild);
    ssh_signal(SIGHUP, killchild);
    ssh_signal(SIGTSTP, suspchild);
    ssh_signal(SIGTTIN, suspchild);
    ssh_signal(SIGTTOU, suspchild);
    ssh_signal(SIGCHLD, sigchld_handler);
    close(c_in);
    close(c_out);
}
"""


# A session's shell or command, started by forking too. start_program is in the place of do_child,
# which set up the child and executed the program in it: what is left to do is choose the program,
# its arguments and its environment.
#
# The environment begins with this program's own, which SshServer was given to pass on, except for
# what belongs to a terminal, which the client's names.
SESSION_DO_EXEC_NO_PTY = r"""
start_program(struct ssh *ssh, Session *s, const char *command, int in,
    int out, int err);

/* What follows `run` in a command SshServer is to run, not a shell, or NULL. */
static const char *
command_to_run(const char *command)
{
    if (command == NULL || strncmp(command, "run", 3) != 0 ||
        (command[3] != ' ' && command[3] != '\0'))
        return NULL;
    return command + 3 + strspn(command + 3, " ");
}

static Session *session_by_channel(int id);

/* What a client's terminal is, for a channel whose session has one. */
int
session_terminal(int channel, unsigned *rows, unsigned *columns,
    const char **type, const char **color)
{
    Session *s = session_by_channel(channel);
    u_int i;

    if (s == NULL || s->ttyfd == -1)
        return 0;
    *rows = s->row;
    *columns = s->col;
    *type = s->term;
    *color = NULL;
    for (i = 0; i < s->num_env; i++) {
        if (strcmp(s->env[i].name, "COLORTERM") == 0)
            *color = s->env[i].val;
    }
    return 1;
}

static void
inherit_environment(char ***env, u_int *envsize)
{
    char **entry, *name, *value;

    for (entry = environ; *entry != NULL; entry++) {
        name = xstrdup(*entry);
        if ((value = strchr(name, '=')) != NULL) {
            *value++ = '\0';
            if (strcmp(name, "TERM") != 0 && strcmp(name, "COLORTERM") != 0)
                child_set_env(env, envsize, name, value);
        }
        free(name);
    }
}

/* The folder of each application a person installed, after the system's, as a Terminal's shell has
 * them: a command's shell reads no file that would add them. */
static void
add_applications(char ***env, u_int *envsize)
{
    static const char folder[] = "/User/Apps";
    char *path = xstrdup(_PATH_STDPATH), *longer;
    struct dirent *entry;
    DIR *applications;

    if ((applications = opendir(folder)) != NULL) {
        while ((entry = readdir(applications)) != NULL) {
            if (entry->d_name[0] == '.' || strchr(entry->d_name, ':') != NULL)
                continue;
            xasprintf(&longer, "%s:%s/%s", path, folder, entry->d_name);
            free(path);
            path = longer;
        }
        closedir(applications);
    }
    child_set_env(env, envsize, "PATH", path);
    free(path);
}

int
do_exec_no_pty(struct ssh *ssh, Session *s, const char *command)
{
    int pin[2], pout[2], perr[2], started;

    if (s == NULL)
        fatal("do_exec_no_pty: no session");
    if (command_to_run(command) != NULL)
        command = "print -u2 'run needs a terminal: ssh -t'; exit 1";
    if (pipe(pin) == -1) {
        error_f("pipe in: %.100s", strerror(errno));
        return -1;
    }
    if (pipe(pout) == -1) {
        error_f("pipe out: %.100s", strerror(errno));
        close(pin[0]);
        close(pin[1]);
        return -1;
    }
    if (pipe(perr) == -1) {
        error_f("pipe err: %.100s", strerror(errno));
        close(pin[0]);
        close(pin[1]);
        close(pout[0]);
        close(pout[1]);
        return -1;
    }
    started = start_program(ssh, s, command, pin[0], pout[1], perr[1]);
    close(pin[0]);
    close(pout[1]);
    close(perr[1]);
    if (started == -1) {
        close(pin[1]);
        close(pout[0]);
        close(perr[0]);
        return -1;
    }
    session_set_fds(ssh, s, pin[1], pout[0], perr[0], s->is_subsystem, 0);
    return 0;
}
"""

# A terminal's output is passed on through a filter: a newline starts the next line on this system's
# terminals (services/terminal.md#screen-operations), and on others only once a carriage return has
# gone back to the first column.
SESSION_DO_EXEC_PTY = r"""
terminal_output(struct ssh *ssh, struct Channel *c, char *text, int length)
{
    int at, start = 0, r = 0;

    for (at = 0; at < length && r == 0; at++) {
        if (text[at] != '\n' || (at > 0 && text[at - 1] == '\r'))
            continue;
        if ((r = sshbuf_put(c->input, text + start, at - start)) == 0)
            r = sshbuf_put(c->input, "\r", 1);
        start = at;
    }
    if (r == 0)
        r = sshbuf_put(c->input, text + start, length - start);
    if (r != 0)
        fatal_fr(r, "channel %d", c->self);
    return 0;
}

int
do_exec_pty(struct ssh *ssh, Session *s, const char *command)
{
    const char *run = command_to_run(command);
    int fdout, ptymaster, started;

    if (s == NULL)
        fatal("do_exec_pty: no session");

    /* Two more of the master end: one to read, and one to change the window's size with. */
    if ((fdout = dup(s->ptyfd)) == -1 || (ptymaster = dup(s->ptyfd)) == -1) {
        error_f("dup: %s", strerror(errno));
        if (fdout != -1)
            close(fdout);
        close(s->ttyfd);
        close(s->ptyfd);
        return -1;
    }
    /* SshServer's to start, which then has the ends of the terminal, or a shell's. */
    if (run != NULL) {
        s->pid = session_run(s->chanid, run, dup(ptymaster), s->ttyfd);
        started = s->pid == -1 ? -1 : 0;
    } else {
        started = start_program(ssh, s, command, s->ttyfd, s->ttyfd, s->ttyfd);
        close(s->ttyfd);
    }
    if (started == -1) {
        s->pid = 0;
        close(fdout);
        close(ptymaster);
        close(s->ptyfd);
        return -1;
    }

    /* What hears of Ctrl-C and of the window's size. */
    if (run == NULL && tcsetpgrp(ptymaster, s->pid) == -1)
        error_f("tcsetpgrp: %s", strerror(errno));

    s->ptymaster = ptymaster;
    session_set_fds(ssh, s, s->ptyfd, fdout, -1, 1, 1);
    channel_register_filter(ssh, s->chanid, terminal_output, NULL, NULL, NULL);
    session_started(s->chanid);
    return 0;
}
"""

SESSION_START_PROGRAM = r"""
start_program(struct ssh *ssh, Session *s, const char *command, int in,
    int out, int err)
{
    const char *shell = s->pw->pw_shell[0] == '\0' ?
        _PATH_BSHELL : s->pw->pw_shell;
    const char *shell0 = strrchr(shell, '/') != NULL ?
        strrchr(shell, '/') + 1 : shell;
    char **env = do_setup_env(ssh, s, shell), login[256];
    char *argv[4] = { (char *)shell0, "-c", (char *)command, NULL };
    posix_spawn_file_actions_t actions;
    pid_t pid = 0;
    int r;
    u_int i;

    /* A login shell is told it is one by the dash. */
    if (command == NULL) {
        snprintf(login, sizeof(login), "-%s", shell0);
        argv[0] = login;
        argv[1] = NULL;
    }
    if ((r = posix_spawn_file_actions_init(&actions)) == 0) {
        if ((r = posix_spawn_file_actions_adddup2(&actions, in,
            STDIN_FILENO)) == 0 &&
            (r = posix_spawn_file_actions_adddup2(&actions, out,
            STDOUT_FILENO)) == 0 &&
            (r = posix_spawn_file_actions_adddup2(&actions, err,
            STDERR_FILENO)) == 0)
            r = posix_spawn(&pid, shell, &actions, NULL, argv, env);
        posix_spawn_file_actions_destroy(&actions);
    }
    for (i = 0; env[i] != NULL; i++)
        free(env[i]);
    free(env);
    if (r != 0) {
        error_f("%s: %s", shell, strerror(r));
        return -1;
    }
    s->pid = pid;
    return 0;
}
"""


def replace_once(source: str, old: str, new: str) -> str:
    if source.count(old) != 1:
        raise SystemExit(f"openssh-port: could not find {old!r} exactly once")
    return source.replace(old, new)


def rewrite_session(source: str) -> str:
    source = replace_function(
        source,
        "int\ndo_exec_no_pty(struct ssh *ssh, Session *s, const char *command)",
        "static int" + SESSION_DO_EXEC_NO_PTY,
    )
    source = replace_function(
        source,
        "int\ndo_exec_pty(struct ssh *ssh, Session *s, const char *command)",
        "int" + SESSION_DO_EXEC_PTY,
    )
    source = replace_once(source, "void\tdo_child(struct ssh *, Session *, const char *);\n", "")
    source = replace_function(
        source, "void\ndo_child(struct ssh *ssh, Session *s, const char *command)", "static int" + SESSION_START_PROGRAM
    )
    source = replace_once(
        source,
        "\t/* Set basic environment. */\n",
        "\tinherit_environment(&env, &envsize);\n\t/* Set basic environment. */\n",
    )
    source = replace_once(
        source,
        '\t\tchild_set_env(&env, &envsize, "PATH",\n\t\t    s->pw->pw_uid == 0 ?  SUPERUSER_PATH : _PATH_STDPATH);\n',
        "\t\tadd_applications(&env, &envsize);\n",
    )
    source = replace_once(source, '#include "session.h"\n', '#include "session.h"\n#include "server.h"\n')
    source = replace_once(
        source,
        "\tpty_change_window_size(s->ptyfd, s->row, s->col, s->xpixel, s->ypixel);\n\treturn 1;\n",
        "\tpty_change_window_size(s->ptyfd, s->row, s->col, s->xpixel, s->ypixel);\n"
        "\tsession_resized(s->chanid, s->row, s->col);\n\treturn 1;\n",
    )
    # There is no mail spool, which a shell would go on looking at.
    source = replace_once(
        source,
        "\tif (!options.use_pam) {\n"
        '\t\tsnprintf(buf, sizeof buf, "%.200s/%.50s",\n'
        "\t\t    _PATH_MAILDIR, pw->pw_name);\n"
        '\t\tchild_set_env(&env, &envsize, "MAIL", buf);\n'
        "\t}\n",
        "",
    )
    # The connection is a local socket to SshServer, whose address says nothing.
    return replace_once(
        source,
        "laddr = get_local_ipaddr(ssh_packet_get_connection_in(ssh));",
        "laddr = xstrdup(ssh_local_ipaddr(ssh));",
    )


def rewrite_server_loop(source: str) -> str:
    # terminals.c's, which passes on what is not a second terminal's to channel_input_data, and waits
    # for SshServer and those terminals beside the connection and the channels.
    source = replace_once(source, '#include "serverloop.h"\n', '#include "serverloop.h"\n#include "server.h"\n')
    source = replace_once(
        source, "SSH2_MSG_CHANNEL_DATA, &channel_input_data);", "SSH2_MSG_CHANNEL_DATA, &session_input_data);"
    )
    source = replace_once(
        source,
        "\tchannel_prepare_poll(ssh, pfdp, npfd_allocp, npfd_activep, 2, &timeout);\n",
        "\tchannel_prepare_poll(ssh, pfdp, npfd_allocp, npfd_activep,\n\t    2 + SESSION_WAITS, &timeout);\n"
        "\tsession_prepare_wait(ssh, *pfdp + 2, &timeout);\n",
    )
    return replace_once(
        source,
        "\t\tchannel_after_poll(ssh, pfd, npfd_active);\n",
        "\t\tchannel_after_poll(ssh, pfd, npfd_active);\n\t\tsession_after_wait(ssh, pfd + 2);\n",
    )


def rewrite(root: Path, scp: Path, sftp: Path, session: Path, server_loop: Path) -> None:
    source = (root / "scp.c").read_text()
    source = replace_function(
        source,
        "do_cmd(char *program, char *host, char *remuser, int port, int subsystem,\n"
        "    char *cmd, int *fdin, int *fdout, pid_t *pid)",
        SCP_DO_CMD,
    )
    scp.write_text(add_include(source))

    source = (root / "sftp.c").read_text()
    source = replace_function(source, "connect_to_server(char *path, char **args, int *in, int *out)", SFTP_CONNECT)
    sftp.write_text(add_include(source))

    session.write_text(
        add_include(rewrite_session((root / "session.c").read_text())).replace(
            "#include <spawn.h>", "#include <dirent.h>\n#include <spawn.h>", 1
        )
    )

    server_loop.write_text(rewrite_server_loop((root / "serverloop.c").read_text()))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--sources", choices=("compat", "libssh", *PROGRAMS))
    parser.add_argument("--version", action="store_true")
    parser.add_argument("outputs", nargs="*", type=Path)
    arguments = parser.parse_args()
    if arguments.version:
        text = (arguments.source / "version.h").read_text()
        version = re.search(r'#define SSH_VERSION\s+"OpenSSH_([^"]+)"', text)[1]
        portable = re.search(r'#define SSH_PORTABLE\s+"([^"]+)"', text)[1]
        print(version + portable)
    elif arguments.sources:
        print("\n".join(str(path) for path in sources(arguments.source, arguments.sources)))
    elif len(arguments.outputs) == 4:
        rewrite(arguments.source, *arguments.outputs)
    else:
        parser.error("expected --sources, --version or the four outputs")


if __name__ == "__main__":
    main()
