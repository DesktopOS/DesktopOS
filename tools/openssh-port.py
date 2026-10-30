#!/usr/bin/env python3
"""Resolve OpenSSH's upstream source lists and rewrite the sources that fork.

    openssh-port.py SOURCE --sources PART   C files, one per line: compat, libssh, or a program
                                            (ssh, scp, sftp, ssh-add, ssh-keygen,
                                            ssh-keyscan)
    openssh-port.py SOURCE --version        the release, such as 10.5p1
    openssh-port.py SOURCE OUTPUT...        write scp.c and sftp.c, starting ssh with posix_spawn,
                                            and authfile.c and readconf.c, without the file mode
                                            checks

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
}

# Written by this script, or replaced by a file in ports/openssh, rather than compiled from upstream.
REWRITTEN = {"scp.c", "sftp.c", "authfile.c", "readconf.c", "getrrsetbyname.c"}

# Only sshd's: password hashing over crypt(), which the C library lacks.
SERVER_ONLY = {"xcrypt.c"}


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


def replace_once(source: str, old: str, new: str) -> str:
    if source.count(old) != 1:
        raise SystemExit(f"openssh-port: could not find {old!r} exactly once")
    return source.replace(old, new)


# Files carry no owner or permission bits, and there is one user, so a mode reports what anyone may
# do and every private key reads as open to others. These are the checks upstream skips on Cygwin
# where the file system has no permission semantics (check_ntsec).
UNCHECKED = "0 /* no file permissions: see ports/openssh/README.md */ && "


def rewrite(root: Path, scp: Path, sftp: Path, authfile: Path, readconf: Path) -> None:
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

    source = (root / "authfile.c").read_text()
    authfile.write_text(
        replace_once(
            source,
            "if ((st.st_uid == getuid()) && (st.st_mode & 077) != 0) {",
            f"if ({UNCHECKED}(st.st_uid == getuid()) && (st.st_mode & 077) != 0) {{",
        )
    )

    source = (root / "readconf.c").read_text()
    readconf.write_text(
        replace_once(
            source,
            "if (((sb.st_uid != 0 && sb.st_uid != getuid()) ||",
            f"if ({UNCHECKED}((sb.st_uid != 0 && sb.st_uid != getuid()) ||",
        )
    )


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
