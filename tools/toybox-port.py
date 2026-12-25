#!/usr/bin/env python3
"""Generate Toybox headers, source lists and installed command names.
Use upstream kconfig.c and mkflags.c for configuration and flag assignments;
implement the remaining source transformations in Python. Read upstream sources
as Latin-1 to preserve their bytes.
--sources prints compile inputs; --commands prints applet names; --rewritten prints
the upstream sources compiled from rewritten copies; the default mode writes
generated headers and those copies."""

from __future__ import annotations

import argparse
import os
import pathlib
import re
import subprocess
import tempfile

# Generated outputs, flat. Meson forbids path separators in custom_target output names, but toys.h and eleven command
# sources include these as "generated/<name>.h", so the real files are flat and a generated/ directory of one-line
# forwarders sits beside them. See write_outputs().
HEADERS = ("config", "newtoys", "flags", "globals", "tags", "help")

# Upstream sources compiled from a rewritten copy, written as toybox-<stem>.c, in place of the original.
# apps/meson.build reads this list with --rewritten.
REWRITTEN = (
    "lib/xwrap.c",
    "toys/net/netcat.c",
    "toys/other/setsid.c",
    "toys/other/taskset.c",
    "toys/other/timeout.c",
    "toys/pending/hexdump.c",
    "toys/posix/env.c",
    "toys/posix/getconf.c",
    "toys/posix/ls.c",
    "toys/posix/nice.c",
    "toys/posix/nohup.c",
    "toys/posix/tar.c",
    "toys/posix/time.c",
    "toys/posix/xargs.c",
)


def read(path: pathlib.Path) -> str:
    return path.read_text(encoding="latin-1")


def write(path: pathlib.Path, text: str) -> None:
    path.write_text(text, encoding="latin-1")


def run(command: list[str], stdin: str = "", **kwargs) -> str:
    """Latin-1 in and out, like read() and write(): help text extracted from the sources is not valid UTF-8, and a
    strict codec would fail the build.
    """
    completed = subprocess.run(command, input=stdin.encode("latin-1"), check=True, capture_output=True, **kwargs)
    return completed.stdout.decode("latin-1")


def build_tool(source_root: pathlib.Path, work: pathlib.Path, host_cc: list[str], name: str) -> pathlib.Path:
    """Compile one of upstream's self-contained host helpers."""
    binary = work / name
    subprocess.run(
        [*host_cc, "-O1", "-o", str(binary), str(source_root / "scripts" / f"{name}.c")],
        check=True,
    )
    return binary


def config_in(source_root: pathlib.Path) -> str:
    """generated/Config.in, as scripts/genconfig.sh's genconfig() function produces it.

    IS_ANDROID and IS_FDPIC are compiler builtins upstream probes for. Neither target defines them, so they are written
    as false rather than probed.
    """
    lines = [f"config IS_{name}\n\tbool\n\tdefault n\n" for name in ("ANDROID", "FDPIC")]

    toys = source_root / "toys"
    # Reverse sorted so posix comes first and example last, as upstream's `sort -s -r` does.
    for group in sorted((p.name for p in toys.iterdir() if (p / "README").exists()), reverse=True):
        directory = toys / group
        if len(list(directory.iterdir())) < 2:
            continue

        title = read(directory / "README").splitlines()[0]
        lines.append(f'menu "{title}"\n')
        for command in sorted(p for p in directory.iterdir() if p.suffix == ".c"):
            lines.append(f"# toys/{group}/{command.name}")
            body: list[str] = []
            for line in read(command).splitlines():
                if line.startswith("*/"):
                    break
                if body or re.match(r"^config [A-Z]", line):
                    body.append(line)
            lines.extend(body)
            lines.append("")
        lines.append("endmenu")

    return "\n".join(lines) + "\n"


def resolve_config(source_root: pathlib.Path, port_root: pathlib.Path, work: pathlib.Path, host_cc: list[str]) -> str:
    """Expands ports/toybox/miniconfig into a full .config, as `make macos_defconfig` does.

    Every symbol must appear: config.h defines USE_x for each line, and newtoys.h uses USE_x for every command in the
    tree whether or not it is built. A missing symbol becomes an undefined function-like macro several hundred lines
    into a preprocessor pass.
    """
    write(work / "Config.in", read(source_root / "Config.in"))
    (work / "generated").mkdir(exist_ok=True)
    write(work / "generated" / "Config.in", config_in(source_root))

    miniconfig = port_root / "miniconfig"
    wanted = set(re.findall(r"^CONFIG_([A-Z0-9_]+)=y", read(miniconfig), re.MULTILINE))

    kconfig = build_tool(source_root, work, host_cc, "kconfig")
    resolved = run([str(kconfig), "-n"], cwd=work, env={**os.environ, "KCONFIG_ALLCONFIG": str(miniconfig)})

    # kconfig silently drops symbols that do not exist or depend on something disabled, which only shows up much later
    # as a command missing from the binary.
    enabled = set(re.findall(r"^CONFIG_([A-Z0-9_]+)=y", resolved, re.MULTILINE))
    if missing := sorted(wanted - enabled):
        raise SystemExit(
            f"{miniconfig}: these symbols did not survive kconfig: {' '.join(missing)}\n"
            "Either they do not exist or something they depend on is off."
        )

    return resolved


def config_header(resolved: str) -> str:
    """Converts .config to CFG_x/USE_x/SKIP_x, as the sed at the top of make.sh does."""
    out = []
    for line in resolved.splitlines():
        if match := re.match(r"^# CONFIG_(.*) is not set", line):
            name = match[1]
            out.append(f"#define CFG_{name} 0\n#define USE_{name}(...)\n#define SKIP_{name}(...) __VA_ARGS__")
        elif match := re.match(r"^CONFIG_(.*)=y", line):
            name = match[1]
            out.append(f"#define CFG_{name} 1\n#define USE_{name}(...) __VA_ARGS__\n#define SKIP_{name}(...)")
        elif match := re.match(r"^CONFIG_(.*)=(.*)", line):
            out.append(f"#define CFG_{match[1]} {match[2]}")
    return "\n".join(out) + "\n"


def toy_sources(source_root: pathlib.Path) -> list[pathlib.Path]:
    return sorted((source_root / "toys").glob("*/*.c"))


def newtoys_header(source_root: pathlib.Path) -> str:
    """One USE_x(NEWTOY(...)) per command, the multiplexer first and the rest sorted by name.

    The sort lets toy_find() binary search the table, so it is required, not cosmetic.
    """
    rows = []
    for path in toy_sources(source_root):
        for line in read(path).splitlines():
            if match := re.match(r"^(USE_[^(]*\(.*TOY\()([^,]*)(,.*)", line):
                rows.append((match[2], match[1] + match[2] + match[3]))
    rows.sort(key=lambda row: row[0])

    return "USE_TOYBOX(NEWTOY(toybox, 0, TOYFLAG_STAYROOT|TOYFLAG_NOHELP))\n" + "\n".join(row[1] for row in rows) + "\n"


def option_strings(
    source_root: pathlib.Path, target_cc: list[str], config: str, newtoys: str, tag: str
) -> dict[str, str]:
    """Runs newtoys.h through the preprocessor and collects each command's option string.

    Pure macro expansion over generated text: the only header included is lib/toyflags.h, a list of bit definitions. The
    target compiler is used because upstream uses $CC, not because anything depends on the target.
    """
    source = (
        (f'#define NEWTOY(aa,bb,cc) aa {tag} bb\n#define OLDTOY(...)\n#include "lib/toyflags.h"\n') + config + newtoys
    )

    expanded = run([*target_cc, "-E", "-I", str(source_root), "-x", "c", "-"], source)

    found = {}
    for line in expanded.splitlines():
        # Join the adjacent string literals left by a USE_x() inside an option string.
        line = re.sub(r'" *"', "", line)
        if line.startswith("#") or not line.strip():
            continue
        if match := re.match(rf"^(\S+) {tag} (.*)$", line):
            # A command with no options expands to 0 or NULL; mkflags expects a quoted blank.
            found[match[1]] = match[2] if '"' in match[2] else '" "'
    return found


def flags_header(
    source_root: pathlib.Path, work: pathlib.Path, host_cc: list[str], target_cc: list[str], config: str, newtoys: str
) -> str:
    """FLAG_x bit assignments, from two preprocessor passes fed to mkflags.

    The first pass uses the configuration as built and the second enables every command. Both are needed: a command may
    share its C file with disabled commands, and the bits it uses must stay where the whole-tree numbering placed them.
    """
    # Pass B is allyesconfig, which appending __VA_ARGS__ to the empty USE_x/SKIP_x produces.
    everything = re.sub(r"(?m)^(#define (?:USE|SKIP)_.*\([^)]*\))$", r"\1 __VA_ARGS__", config)

    built = option_strings(source_root, target_cc, config, newtoys, "A")
    every = option_strings(source_root, target_cc, everything, newtoys, "B")

    blank = '" "'
    triplets = "".join(f"{name} {built.get(name, blank)} {every[name]}\n" for name in sorted(every))

    mkflags = build_tool(source_root, work, host_cc, "mkflags")
    return run([str(mkflags)], triplets)


def globals_header(sources: list[pathlib.Path]) -> str:
    """Each command's GLOBALS() block as a struct, and the union of all of them.

    Each struct is named after the FOR_x define preceding the block in the same file, so a file with several commands
    gets one struct per command.
    """
    structs: list[str] = []
    names: list[str] = []
    for path in sources:
        current = None
        inside = False
        for line in read(path).splitlines():
            if match := re.match(r"^#define[ \t]*FOR_([^ \t]*)", line):
                current = match[1]
            elif line.startswith("GLOBALS("):
                inside = True
                names.append(current)
                structs.append(f"struct {current}_data {{")
            elif inside and line.startswith(")"):
                inside = False
                structs.append("};\n")
            elif inside:
                structs.append(line)

    union = ["extern union global_union {"]
    union += [f"\tstruct {name}_data {name};" for name in names]
    union.append("} this;")

    return "\n".join(structs + union) + "\n"


def tags_header(source_root: pathlib.Path) -> str:
    """Index and bit macros for each TAGGED_ARRAY(), over the whole tree rather than only what is built.

    Past 31 entries the bit must be a long long, hence the LL upstream appends.
    """
    out: list[str] = []
    for path in toy_sources(source_root):
        inside = False
        head = ""
        index = 0
        for line in read(path).splitlines():
            if match := re.search(r"TAGGED_ARRAY\(([^,]*),", line):
                inside = True
                head = re.sub(r"[^\w]", "_", match[1])
                index = 0
                continue
            if not inside:
                continue
            if line.startswith(")"):
                inside = False
                continue
            for entry in re.findall(r'\{"([^"]*)"', line):
                # Upstream's sed keeps the separator it inserts before every quoted tag in the name: TAGGED_ARRAY(CP,
                # {"mode"}) becomes CP_mode and _CP_mode. The underscore matters because command sources use those names
                # as bit masks.
                name = head + "_" + re.sub(r"[^\w]", "_", entry)
                width = "LL" if index >= 31 else ""
                # The padding reproduces upstream's `printf %*s` field width, so a diff against a native build is empty.
                out.append(f"#define {name}{' ' * max(0, 32 - len(name))}{index}")
                out.append(f"#define _{name}{' ' * max(0, 31 - len(name))}(1{width}<<{index})")
                index += 1
    return "\n".join(out) + "\n"


def replace_once(source: str, old: str, new: str) -> str:
    """Fails the build, rather than quietly dropping the change, if upstream no longer has the text."""
    if source.count(old) != 1:
        raise SystemExit(f"toybox-port: could not find {old!r} exactly once")
    return source.replace(old, new)


def replace_function(source: str, signature: str, replacement: str) -> str:
    """Replaces a function definition, from its signature to its closing brace."""
    start = source.find(signature)
    if start < 0 or source.count(signature) != 1:
        raise SystemExit(f"toybox-port: could not find {signature!r} exactly once")
    depth = 0
    for index in range(source.index("{", start), len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[:start] + replacement + source[index + 1 :]
    raise SystemExit(f"toybox-port: unterminated body for {signature!r}")


# xargs vforks and sets up the child before xexec(). The same setup becomes arguments to
# xpopen_both(), which ports/toybox/portability.c implements with posix_spawn: the slot variable goes
# into this process's environment, which the child is given, and standard input is the descriptor
# the child would have opened, unless -a leaves it inherited. A child that cannot be started counts
# as one that exited with 127, which waitchild() would have reported.
XARGS_CHILD = (
    """    if (!(pid = XVFORK())) {
      if (!TT.a) close(0);
      if (TT.process_slot_var)
        xsetenv(xmprintf("%s=%d", TT.process_slot_var, slot), 0);
      xopen_stdio(FLAG(o) ? "/dev/tty" : "/dev/null", O_RDONLY|O_CLOEXEC);
      xexec(out);
    }
""",
    """    if (TT.process_slot_var)
      xsetenv(xmprintf("%s=%d", TT.process_slot_var, slot), 0);
    {
      int fds[2] = {TT.a ? 0 : xopen(FLAG(o) ? "/dev/tty" : "/dev/null", O_RDONLY), 1};

      pid = xpopen_both(out, fds);
      if (fds[0]) close(fds[0]);
      if (!pid) TT.np--, toys.exitval = 127;
    }
""",
)


# env replaces itself with the command, and there is no exec. It starts the command as a child with
# the environment it built, waits, and exits with the child's status, or with upstream's 126 or 127
# when the command cannot be started. The name is resolved as every other child's is (see
# spawn_command() in ports/toybox/portability.c), so upstream's PATH search goes too.
ENV_CHILD = (
    (
        """  char **ev = toys.optargs, **ee = 0, **set QUIET, *path = getenv("PATH");
  struct string_list *sl = 0;
""",
        """  char **ev = toys.optargs, **ee = 0, **set QUIET;
""",
    ),
    (
        """      if (!strncmp(*ev, "PATH=", 5)) path=(*ev)+5;
""",
        "",
    ),
    (
        """
      // unfortunately, posix has no exec combining p and e, so do p ourselves
      if (!strchr(ex, '/') && path) {
         errno = ENOENT;
         for (sl = find_in_path(path, ex); sl; sl = sl->next)
           execve(sl->str, ev, ee ? : environ);
      } else execve(ex, ev, ee ? : environ);
      perror_msg("exec %s", ex);
      _exit(126+(errno == ENOENT));
""",
        """      pid_t pid;
      int error = spawn_command(&pid, 0, ex, ev, ee ? : environ);

      if (error) {
        errno = error;
        perror_msg("exec %s", ex);
        _exit(126+(error == ENOENT));
      }
      toys.exitval = xwaitpid(pid);
      return;
""",
    ),
)


# time vforks and execs the command it times. It starts it as a child instead, resolved as every
# other child is, and reads the child's processor time from wait4() as before. A command that
# cannot be started is reported with upstream's 126 or 127, as its child would have exited, but
# with no times printed.
TIME_CHILD = (
    """  if (!(pid = XVFORK())) xexec(toys.optargs);
""",
    """  if ((ii = spawn_command(&pid, 0, *toys.optargs, toys.optargs, environ))) {
    errno = ii;
    perror_msg("exec %s", *toys.optargs);
    toys.exitval = 126+(ii == ENOENT);
    return;
  }
""",
)


# nice changes its own niceness and nohup ignores SIGHUP, and each replaces itself with the command.
# Each starts the command as a child instead, waits, and exits with the child's status, or with
# upstream's 126 or 127 when the command cannot be started, as env does. nice's child starts at its
# lowered level (childPriority() in user-include/base/spawn.h). nohup's does not inherit the ignored
# SIGHUP, but a hang-up a shell passes on reaches only nohup, the job's process, and not what it
# starts (services/terminal.md#interrupts-and-window-changes).
EXEC_AS_CHILD = (
    """  xexec(toys.optargs);
""",
    """  pid_t pid;
  int error = spawn_command(&pid, 0, *toys.optargs, toys.optargs, environ);

  if (error) {
    errno = error;
    perror_msg("exec %s", *toys.optargs);
    toys.exitval = 126+(error == ENOENT);
    return;
  }
  toys.exitval = xwaitpid(pid);
""",
)


# tar reading a compressed archive it cannot seek back in moves the decompressor's input pipe to
# descriptor zero, so the copy of itself that unpacks the decompressor's output does not inherit a
# spare end of it, and then reads the rest of the archive from TT.fd. When the archive is standard
# input, TT.fd is that zero, now the pipe's write end, so only the 512 bytes read to detect the
# compression reach the decompressor. Upstream's tests pass because their archives are smaller than
# that. The archive's descriptor is kept by moving it first.
TAR_STANDARD_INPUT = (
    """        // dirty trick: move gzip input pipe to stdin so child closes spare copy
        dup2(pipefd[0], 0);
""",
    """        // dirty trick: move gzip input pipe to stdin so child closes spare copy
        if (!TT.fd) TT.fd = xdup(0);
        dup2(pipefd[0], 0);
""",
)


# timeout ends its wait for the command with a SIGCHLD handler that reads the status from its
# siginfo_t and leaves by siglongjmp(), and puts the command in its own process group from a
# callback in the child. A handler here must return and is told only the signal number
# (kernel/attention.md#the-c-library), and there are no process groups, so a negated ID already
# names the one process. Here the handler does nothing but interrupt the poll(), and the loop
# collects the command with waitpid() when it has ended. Without -i, nothing is polled and poll()
# only waits for the time to run out; upstream polls the write end of a pipe nobody writes to. The
# remaining time is kept as a deadline, since an interrupted poll() starts again. A command that
# cannot be started exits with 127, as one the port starts otherwise counts.
TIMEOUT_CHILD = (
    """static void handler(int sig, siginfo_t *si)
{
  TT.rc = si->si_status + ((si->si_code!=CLD_EXITED)<<7);
  siglongjmp(TT.sj, 1);
}

static long nantomil(struct timespec *ts)
{
  return ts->tv_sec*1000+ts->tv_nsec/1000000;
}

static void callback(char *argv[])
{
  if (!FLAG(foreground)) setpgid(0, 0);
}

void timeout_main(void)
{
  int ii, ms, nextsig = SIGTERM;
  struct timespec tts, kts;

  // Use same ARGFAIL value for any remaining parsing errors
  toys.exitval = 125;
  xparsetimespec(*toys.optargs, &tts);
  if (TT.k) xparsetimespec(TT.k, &kts);
  if (TT.s && -1==(nextsig = sig_to_num(TT.s))) error_exit("bad -s: '%s'",TT.s);

  toys.exitval = 0;
  TT.pfd.events = POLLIN;
  TT.fds[1] = -1;
  if (sigsetjmp(TT.sj, 1)) goto done;
  xsignal_flags(SIGCHLD, handler, SA_NOCLDSTOP|SA_SIGINFO);

  TT.pid = xpopen_setup(toys.optargs+1, FLAG(i) ? TT.fds : 0, callback);
  xsignal(SIGTTIN, SIG_IGN);
  xsignal(SIGTTOU, SIG_IGN);
  xsignal(SIGTSTP, SIG_IGN);
  if (!FLAG(i)) xpipe(TT.fds);
  TT.pfd.fd = TT.fds[1];
  ms = nantomil(&tts);
  for (;;) {
    if (1 != xpoll(&TT.pfd, 1, ms)) {
      if (FLAG(v))
        perror_msg("sending signal %s to command %s", num_to_sig(nextsig),
          toys.optargs[1]);
      toys.exitval = (nextsig==9) ? 137 : 124;
      kill(FLAG(foreground) ? TT.pid : -TT.pid, nextsig);
      if (!TT.k || nextsig==SIGKILL) break;
      nextsig = SIGKILL;
      ms = nantomil(&kts);

      continue;
    }
    if (TT.pfd.revents&POLLIN) {
      errno = 0;
      if (1>(ii = read(TT.fds[1], toybuf, sizeof(toybuf)))) {
        if (errno==EINTR) continue;
        break;
      }
      writeall(1, toybuf, ii);
    }
    if (TT.pfd.revents&POLLHUP) break;
  }
done:
  xpclose_both(TT.pid, TT.fds);

  if (FLAG(preserve_status) || !toys.exitval) toys.exitval = TT.rc;
}
""",
    """// ported: see TIMEOUT_CHILD in tools/toybox-port.py.
static void handler(int sig)
{
}

static long nantomil(struct timespec *ts)
{
  return ts->tv_sec*1000+ts->tv_nsec/1000000;
}

void timeout_main(void)
{
  int ii, nextsig = SIGTERM, status, watched = FLAG(i);
  long long period, deadline, ms;
  struct timespec tts, kts;

  // Use same ARGFAIL value for any remaining parsing errors
  toys.exitval = 125;
  xparsetimespec(*toys.optargs, &tts);
  if (TT.k) xparsetimespec(TT.k, &kts);
  if (TT.s && -1==(nextsig = sig_to_num(TT.s))) error_exit("bad -s: '%s'",TT.s);

  toys.exitval = 0;
  TT.pfd.events = POLLIN;
  TT.fds[1] = -1;
  xsignal_flags(SIGCHLD, handler, SA_NOCLDSTOP|SA_RESTART);

  if (!(TT.pid = xpopen_setup(toys.optargs+1, FLAG(i) ? TT.fds : 0, 0))) {
    toys.exitval = 127;
    return;
  }
  xsignal(SIGTTIN, SIG_IGN);
  xsignal(SIGTTOU, SIG_IGN);
  xsignal(SIGTSTP, SIG_IGN);
  TT.pfd.fd = TT.fds[1];
  deadline = millitime()+(period = nantomil(&tts));
  for (;;) {
    if (TT.pid == waitpid(TT.pid, &status, WNOHANG)) {
      TT.rc = WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status)+128;
      TT.pid = 0;
      break;
    }
    if (0>(ms = deadline-millitime())) ms = 0;
    if (-1 == (ii = poll(&TT.pfd, watched, ms))) {
      if (errno==EINTR) continue;
      perror_exit("poll");
    }
    if (!ii) {
      if (FLAG(v))
        perror_msg("sending signal %s to command %s", num_to_sig(nextsig),
          toys.optargs[1]);
      toys.exitval = (nextsig==9) ? 137 : 124;
      kill(FLAG(foreground) ? TT.pid : -TT.pid, nextsig);
      if (!TT.k || nextsig==SIGKILL) break;
      nextsig = SIGKILL;
      deadline = millitime()+(period = nantomil(&kts));

      continue;
    }
    if (TT.pfd.revents&POLLIN) {
      errno = 0;
      if (1>(ii = read(TT.fds[1], toybuf, sizeof(toybuf)))) {
        if (errno==EINTR) continue;
        break;
      }
      writeall(1, toybuf, ii);
      deadline = millitime()+period;
    }
    if (TT.pfd.revents&POLLHUP) break;
  }

  if (TT.pid) TT.rc = xpclose_both(TT.pid, TT.fds);
  else if (TT.fds[1]>1) close(TT.fds[1]);

  if (FLAG(preserve_status) || !toys.exitval) toys.exitval = TT.rc;
}
""",
)


# setsid makes a session and replaces itself with the command, forking first when it already leads
# one. There are no sessions: a terminal's signals reach the process its master end names, which a
# shell passes on only to the processes of its job (services/terminal.md#interrupts-and-window-changes).
# So setsid starts the command as a child, which is outside that job, and exits, or with -w waits
# and exits with the command's status. A terminal's session is set from its master end, so -c and
# -d change nothing, as upstream's ioctls would not from this side.
SETSID_CHILD = (
    """  // setsid() fails if we're already session leader, ala "exec setsid" from sh.
  // Second call can't fail, so loop won't continue endlessly.
  while (setsid()<0) {
    pid_t pid;

    // This must be before vfork() or tcsetpgrp() will hang waiting for parent.
    setpgid(0, 0);

    pid = XVFORK();
    if (pid) {
      i = 0;
      if (FLAG(w)) {
        i = 127;
        if (pid>0) i = xwaitpid(pid);
      }
      _exit(i);
    }
  }

  if (FLAG(c)) {
    ioctl(0, TIOCSCTTY, TT.c>1);
    tcsetpgrp(0, getpid());
  } if (FLAG(d) && (i = open("/dev/tty", O_RDONLY)) != -1) {
    ioctl(i, TIOCNOTTY);
    close(i);
  }
  xexec(toys.optargs);
""",
    """  pid_t pid;

  // ported: see SETSID_CHILD in tools/toybox-port.py.
  if ((i = spawn_command(&pid, 0, *toys.optargs, toys.optargs, environ))) {
    errno = i;
    perror_msg("exec %s", *toys.optargs);
    toys.exitval = 126+(i == ENOENT);
    return;
  }
  if (FLAG(w)) toys.exitval = xwaitpid(pid);
""",
)


# netcat, listening with a command, forks for each connection under -L and execs the command with
# the connection as its standard streams. It starts the command as a child with those streams
# instead, which this process serves to it (library/README.md#the-c-library), and under -L goes on
# to the next connection; under -l it waits and exits with the command's status, or with upstream's
# 126 or 127 when it cannot be started. SIGCHLD is ignored only under -L, where nothing collects the
# children: ignoring it would leave none for -l to collect. Without -p, -l and -L print the port
# and stay in the foreground, as upstream does without fork.
NETCAT_CHILD = (
    (
        """  xsignal(SIGCHLD, SIG_IGN);
""",
        """  if (FLAG(L)) xsignal(SIGCHLD, SIG_IGN);
""",
    ),
    (
        """        // Fork a child as necessary. Parent cleans up and continues here.
        if (toys.optc && FLAG(L)) NOEXIT(child = XVFORK());
        if (child) {
          close(in1);
          continue;
        }

        if (FLAG(u))
          xconnect(in1, (void *)toybuf, sizeof(struct sockaddr_storage));

        // Cleanup and redirect for exec
        if (toys.optc) {
          // Do we need a tty?
// TODO nommu and -t only affects server mode...
//        if (FLAG(t)) child = forkpty(&fdout, NULL, NULL, NULL);

          close(sockfd);
          dup2(in1, 0);
          dup2(in1, 1);
          if (FLAG(E)) dup2(in1, 2);
          if (in1>2) close(in1);
          xexec(toys.optargs);
""",
        """        if (FLAG(u))
          xconnect(in1, (void *)toybuf, sizeof(struct sockaddr_storage));

        // ported: see NETCAT_CHILD in tools/toybox-port.py.
        if (toys.optc) {
          posix_spawn_file_actions_t actions;
          int error;

          posix_spawn_file_actions_init(&actions);
          posix_spawn_file_actions_adddup2(&actions, in1, 0);
          posix_spawn_file_actions_adddup2(&actions, in1, 1);
          if (FLAG(E)) posix_spawn_file_actions_adddup2(&actions, in1, 2);
          error = spawn_command(&child, &actions, *toys.optargs, toys.optargs,
            environ);
          posix_spawn_file_actions_destroy(&actions);
          close(in1);
          if (error) {
            errno = error;
            perror_msg("exec %s", *toys.optargs);
            if (!FLAG(L)) toys.exitval = 126+(error == ENOENT);
          } else if (!FLAG(L)) toys.exitval = xwaitpid(child);
""",
    ),
)


# taskset.c holds nproc as well as taskset, and reaches the affinity calls through Linux system call
# numbers, which nothing here has. taskset is not built: it sets another process's affinity by ID,
# and there is no affinity for a program to set. A program's threads run on any processor the
# kernel started, so nproc reports that many, as sysconf() counts them, with or without --all.
TASKSET_AFFINITY = (
    (
        """#define sched_setaffinity(pid, size, cpuset) \\
  syscall(__NR_sched_setaffinity, (pid_t)pid, (size_t)size, (void *)cpuset)
#define sched_getaffinity(pid, size, cpuset) \\
  syscall(__NR_sched_getaffinity, (pid_t)pid, (size_t)size, (void *)cpuset)
""",
        """// ported: see TASKSET_AFFINITY in tools/toybox-port.py.
#define sched_setaffinity(pid, size, cpuset) (errno = ENOSYS, -1)
#define sched_getaffinity(pid, size, cpuset) (errno = ENOSYS, -1)
""",
    ),
    (
        """void nproc_main(void)
{
  unsigned i, j, nproc = 0;
  DIR *dd;

  // This can only detect 32768 processors. Call getaffinity and count bits.
  if (!toys.optflags && -1!=sched_getaffinity(getpid(), 4096, toybuf))
    for (i = 0; i<4096; i++)
      if (toybuf[i]) for (j=0; j<8; j++) if (toybuf[i]&(1<<j)) nproc++;

  // If getaffinity failed or --all, count cpu entries in sysfs
  // (/proc/cpuinfo filters out hot-unplugged CPUs, sysfs doesn't)
  if (!nproc && (dd = opendir("/sys/devices/system/cpu"))) {
    struct dirent *de;
    char *ss;

    while ((de = readdir(dd))) {
      if (smemcmp(de->d_name, "cpu", 3)) continue;
      for (ss = de->d_name+3; isdigit(*ss); ss++);
      if (!*ss) nproc++;
    }
    closedir(dd);
  }

  xprintf("%u\\n", nproc ? : 1);
}
""",
        """void nproc_main(void)
{
  // ported: see TASKSET_AFFINITY in tools/toybox-port.py.
  long nproc = sysconf(_SC_NPROCESSORS_ONLN);

  xprintf("%ld\\n", nproc>0 ? nproc : 1);
}
""",
    ),
)


# getconf lists every name POSIX gives sysconf() and pathconf(), and the C library defines most but
# not all of them. Upstream answers "undefined" for those macOS lacks by defining them as -1, which
# sysconf() and pathconf() refuse, and the rest are defined the same way here.
GETCONF_NAMES = (
    """// This is missing on glibc (bionic has it).
#ifndef _SC_XOPEN_UUCP
#define _SC_XOPEN_UUCP -1
#endif
""",
    """// This is missing on glibc (bionic has it).
#ifndef _SC_XOPEN_UUCP
#define _SC_XOPEN_UUCP -1
#endif

// ported: see GETCONF_NAMES in tools/toybox-port.py.
#ifndef _PC_ASYNC_IO
#define _PC_ASYNC_IO -1
#endif
#ifndef _PC_PRIO_IO
#define _PC_PRIO_IO -1
#endif
#ifndef _PC_SYNC_IO
#define _PC_SYNC_IO -1
#endif
#ifndef _SC_TRACE_EVENT_NAME_MAX
#define _SC_TRACE_EVENT_NAME_MAX -1
#endif
#ifndef _SC_TRACE_NAME_MAX
#define _SC_TRACE_NAME_MAX -1
#endif
#ifndef _SC_TRACE_SYS_MAX
#define _SC_TRACE_SYS_MAX -1
#endif
#ifndef _SC_TRACE_USER_EVENT_MAX
#define _SC_TRACE_USER_EVENT_MAX -1
#endif
#ifndef _SC_V7_ILP32_OFF32
#define _SC_V7_ILP32_OFF32 -1
#endif
#ifndef _SC_V7_ILP32_OFFBIG
#define _SC_V7_ILP32_OFFBIG -1
#endif
#ifndef _SC_V7_LP64_OFF64
#define _SC_V7_LP64_OFF64 -1
#endif
#ifndef _SC_V7_LPBIG_OFFBIG
#define _SC_V7_LPBIG_OFFBIG -1
#endif
#ifndef _SC_XOPEN_STREAMS
#define _SC_XOPEN_STREAMS -1
#endif
""",
)


# hexdump prints a last line shorter than 16 bytes only once the file it is in is the last named,
# which it tells by the count of files read so far equaling the count of arguments. Standard input
# is read with no arguments, so a short last line from it is never printed: `printf hello | hexdump
# -C` prints only the offset. Reaching the count is enough.
HEXDUMP_LAST_LINE = (
    """    if (TT.pos + TT.bc == TT.s+TT.n || TT.fn == toys.optc || TT.bc == 16) {
""",
    """    if (TT.pos + TT.bc == TT.s+TT.n || TT.fn >= toys.optc || TT.bc == 16) {
""",
)


# ls describes a directory's files as a table to a Terminal that draws tables, through
# ports/toybox/describe.cpp. What an option asks for of text, its form or how names or blocks are
# written, is text, and so is -R, whose folders would each be a table of their own.
LS_TABLE = (
    (
        """#define FOR_ls
#include "toys.h"
""",
        """#define FOR_ls
#include "toys.h"
#include "describe.h"

// ported: see LS_TABLE in tools/toybox-port.py.
static int tables;
""",
    ),
    (
        """// Display a list of dirtree entries, according to current format
""",
        """// ported: writes the entries as a table. Returns 0 if they are to be text.
static int print_table(struct dirtree *indir, struct dirtree **sort,
  unsigned long dtlen)
{
  char *when = FLAG(c) ? "Changed" : FLAG(u) ? "Accessed" : "Modified",
    *by = "name", size[64], mode[16], name[2] = "";
  int descending = FLAG(r);
  struct file_table *table;
  unsigned long ul;

  if (TT.sort || (toys.optflags&(FLAG_U|FLAG_X|FLAG_X21))) by = "";
  else if (FLAG(S) || FLAG(t) || (!FLAG(l) && (FLAG(c)||FLAG(u)))) {
    by = FLAG(S) ? "size" : "time";
    descending = !FLAG(r);
  }
  if (!(table = file_table_create(FLAG(l), when, by, descending))) return 0;

  for (ul = 0; ul<dtlen; ul++) {
    struct dirtree *dt = sort[ul];
    struct stat *st = &dt->st;
    int zap = !st->st_blksize && !st->st_dev && !st->st_ino;
    char *path, *full, *named;
    struct table_file file = {.size = size, .mode = mode};

    if (S_ISDIR(st->st_mode) && !indir->parent && !FLAG(d)) continue;
    TT.nl_title = 1;

    mode_to_string(st->st_mode, mode);
    if (zap) memset(mode+1, '?', 9), strcpy(size, "?");
    else if (S_ISCHR(st->st_mode) || S_ISBLK(st->st_mode))
      sprintf(size, "%d, %d", dev_major(st->st_rdev), dev_minor(st->st_rdev));
    else if (FLAG(l) && !FLAG(h))
      sprintf(size, "%lld", (long long)st->st_size);
    else {
      human_readable(size, st->st_size, HR_SPACE|HR_B);
      if (st->st_size>999) strcat(size, "B");
    }

    // What is in the working directory goes by its name alone.
    path = full = dirtree_path(dt, 0);
    if (strstart(&path, "./")) while (*path=='/') path++;
    if (!*path) path = full;
    *name = endtype(st);
    file.path = path;
    file.name = named = xmprintf("%s%s", dt->name, name);
    if (FLAG(l) && S_ISLNK(st->st_mode)) file.target = dt->symlink;
    file.owner = zap ? "?" : getusername(st->st_uid);
    file.group = zap ? "?" : getgroupname(st->st_gid);
    if (!zap) file.status = st;
    file_table_add(table, &file);
    free(named);
    free(full);
  }
  fflush(stdout);

  return file_table_write(table);
}

// Display a list of dirtree entries, according to current format
""",
    ),
    (
        """    if (!FLAG(U)) qsort(sort, dtlen, sizeof(void *), (void *)compare);
""",
        """    if (!FLAG(U)) qsort(sort, dtlen, sizeof(void *), (void *)compare);
    if (tables && dtlen && print_table(indir, sort, dtlen)) goto shown;
""",
    ),
    (
        """  if (width) xputc('\\n');

  // Free directory entries, recursing first if necessary.

""",
        """  if (width) xputc('\\n');

shown:
  // Free directory entries, recursing first if necessary.

""",
    ),
    (
        """  // Do we have an implied -1
""",
        """  tables = !(toys.optflags&(FLAG_1|FLAG_C|FLAG_N|FLAG_R|FLAG_Z|FLAG_b|FLAG_f|
    FLAG_g|FLAG_i|FLAG_m|FLAG_n|FLAG_o|FLAG_q|FLAG_s|FLAG_w|FLAG_x|FLAG_full_time|
    FLAG_show_control_chars)) && TT.l<2 && file_table_wanted();

  // Do we have an implied -1
""",
    ),
)


def rewritten_sources(source_root: pathlib.Path, resolved: str) -> dict[str, str]:
    """The REWRITTEN files' replacements, by stem.

    A command that is not built gets an empty file, since its GLOBALS() block is then absent from
    globals.h and the command would not compile.
    """
    xwrap = replace_function(
        read(source_root / "lib" / "xwrap.c"),
        "pid_t xpopen_setup(char **argv, int *pipes, void (*callback)(char **argv))",
        "// xpopen_setup() is ports/toybox/portability.c's, which starts the child with posix_spawn.",
    )

    xargs = ""
    if re.search(r"^CONFIG_XARGS=y", resolved, re.MULTILINE):
        xargs = replace_once(read(source_root / "toys" / "posix" / "xargs.c"), *XARGS_CHILD)

    env = ""
    if re.search(r"^CONFIG_ENV=y", resolved, re.MULTILINE):
        env = read(source_root / "toys" / "posix" / "env.c")
        for old, new in ENV_CHILD:
            env = replace_once(env, old, new)

    nice = ""
    if re.search(r"^CONFIG_NICE=y", resolved, re.MULTILINE):
        nice = replace_once(read(source_root / "toys" / "posix" / "nice.c"), *EXEC_AS_CHILD)

    nohup = ""
    if re.search(r"^CONFIG_NOHUP=y", resolved, re.MULTILINE):
        nohup = replace_once(read(source_root / "toys" / "posix" / "nohup.c"), *EXEC_AS_CHILD)

    timeout = ""
    if re.search(r"^CONFIG_TIMEOUT=y", resolved, re.MULTILINE):
        timeout = replace_once(read(source_root / "toys" / "other" / "timeout.c"), *TIMEOUT_CHILD)

    setsid = ""
    if re.search(r"^CONFIG_SETSID=y", resolved, re.MULTILINE):
        setsid = replace_once(read(source_root / "toys" / "other" / "setsid.c"), *SETSID_CHILD)

    netcat = ""
    if re.search(r"^CONFIG_NETCAT=y", resolved, re.MULTILINE):
        netcat = read(source_root / "toys" / "net" / "netcat.c")
        for old, new in NETCAT_CHILD:
            netcat = replace_once(netcat, old, new)

    getconf = ""
    if re.search(r"^CONFIG_GETCONF=y", resolved, re.MULTILINE):
        getconf = replace_once(read(source_root / "toys" / "posix" / "getconf.c"), *GETCONF_NAMES)

    ls = ""
    if re.search(r"^CONFIG_LS=y", resolved, re.MULTILINE):
        ls = read(source_root / "toys" / "posix" / "ls.c")
        for old, new in LS_TABLE:
            ls = replace_once(ls, old, new)

    hexdump = ""
    if re.search(r"^CONFIG_HEXDUMP=y", resolved, re.MULTILINE):
        hexdump = replace_once(read(source_root / "toys" / "pending" / "hexdump.c"), *HEXDUMP_LAST_LINE)

    # One file for both commands, built if either is.
    taskset = ""
    if re.search(r"^CONFIG_(TASKSET|NPROC)=y", resolved, re.MULTILINE):
        taskset = read(source_root / "toys" / "other" / "taskset.c")
        for old, new in TASKSET_AFFINITY:
            taskset = replace_once(taskset, old, new)

    time = ""
    if re.search(r"^CONFIG_TIME=y", resolved, re.MULTILINE):
        time = replace_once(read(source_root / "toys" / "posix" / "time.c"), *TIME_CHILD)

    tar = ""
    if re.search(r"^CONFIG_TAR=y", resolved, re.MULTILINE):
        tar = replace_once(read(source_root / "toys" / "posix" / "tar.c"), *TAR_STANDARD_INPUT)

    return {
        "xwrap": xwrap,
        "netcat": netcat,
        "setsid": setsid,
        "taskset": taskset,
        "timeout": timeout,
        "hexdump": hexdump,
        "env": env,
        "getconf": getconf,
        "ls": ls,
        "nice": nice,
        "nohup": nohup,
        "tar": tar,
        "time": time,
        "xargs": xargs,
    }


def selected_sources(source_root: pathlib.Path, resolved: str) -> list[pathlib.Path]:
    """main.c, lib/, and the command files the configuration enables.

    A file is included if it declares a NEWTOY/OLDTOY under a USE_x that is enabled. The rest would compile unreachable
    command bodies, and several do not build against this C library.
    """
    enabled = set(re.findall(r"^CONFIG_([A-Z0-9_]+)=y", resolved, re.MULTILINE))
    names = "|".join(sorted(enabled))
    pattern = re.compile(rf"^USE_({names})\(.*TOY\(", re.MULTILINE)

    selected = [source_root / "main.c"]
    # lib/portability.c is replaced by the port's own, since it supports only Linux and BSD.
    selected += sorted(p for p in (source_root / "lib").glob("*.c") if p.name != "portability.c")
    selected += [path for path in toy_sources(source_root) if pattern.search(read(path))]
    return selected


def command_names(resolved: str, source_root: pathlib.Path) -> list[str]:
    """Every command the resolved configuration includes, sorted.

    The install creates links to the multicall binary under these names, so they are read from the sources rather than
    listed by hand; a name not here would be a link to a command the binary does not implement.
    """
    enabled = set(re.findall(r"^CONFIG_([A-Z0-9_]+)=y", resolved, re.MULTILINE))
    commands = set()
    for path in toy_sources(source_root):
        for line in read(path).splitlines():
            match = re.match(r"^USE_([A-Z0-9_]+)\(.*TOY\(([^,]*),", line)
            if match and (match[1] in enabled):
                commands.add(match[2].strip())

    return sorted(commands)


def write_outputs(outputs: dict[str, pathlib.Path], generated: dict[str, str]) -> None:
    """The flat headers, plus the generated/ directory that eleven command sources include."""
    for name, contents in generated.items():
        write(outputs[f"toybox-{name}.h"], contents)

    directory = next(iter(outputs.values())).parent / "generated"
    directory.mkdir(exist_ok=True)
    for name in generated:
        write(directory / f"{name}.h", f'#include "../toybox-{name}.h"\n')


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("source_root", type=pathlib.Path)
    parser.add_argument("port_root", type=pathlib.Path)
    # Each a command with its words separated by semicolons, as Meson's cmd_array() joined.
    parser.add_argument("--host-cc", default="cc")
    parser.add_argument("--target-cc", default="")
    parser.add_argument("--sources", action="store_true")
    parser.add_argument("--commands", action="store_true")
    parser.add_argument("--rewritten", action="store_true")
    parser.add_argument("outputs", nargs="*", type=pathlib.Path)

    # Intermixed, since meson passes the outputs after --host-cc, which parse_args() would reject
    # once the first two positionals have been matched.
    arguments = parser.parse_intermixed_args()

    if arguments.rewritten:
        print("\n".join(REWRITTEN))
        return

    # kconfig and the preprocessor passes run in their own working directory, so every path passed to them must be
    # absolute.
    source_root = arguments.source_root.resolve()
    port_root = arguments.port_root.resolve()
    if not (source_root / "toys.h").exists():
        raise SystemExit(
            "The toybox submodule is empty. Populate it with:\n"
            "    git submodule update --init --depth 1 external/toybox"
        )

    host_cc = arguments.host_cc.split(";")
    with tempfile.TemporaryDirectory() as name:
        work = pathlib.Path(name)
        resolved = resolve_config(source_root, port_root, work, host_cc)

        if arguments.sources:
            rewritten = {source_root / name for name in REWRITTEN}
            sources = [path for path in selected_sources(source_root, resolved) if path not in rewritten]
            print("\n".join(str(path) for path in sources))
            return

        if arguments.commands:
            print("\n".join(command_names(resolved, source_root)))
            return

        config = config_header(resolved)
        newtoys = newtoys_header(source_root)
        target_cc = arguments.target_cc.split(";") if arguments.target_cc else host_cc

        generated = {
            "config": config,
            "newtoys": newtoys,
            "flags": flags_header(source_root, work, host_cc, target_cc, config, newtoys),
            "globals": globals_header(selected_sources(source_root, resolved)),
            "tags": tags_header(source_root),
            "help": run([str(work / "kconfig"), "-h"], cwd=work),
        }
        rewritten = rewritten_sources(source_root, resolved)
        if set(rewritten) != {pathlib.PurePath(name).stem for name in REWRITTEN}:
            raise SystemExit("toybox-port: rewritten_sources() and REWRITTEN name different files")

    outputs = {path.name: path for path in arguments.outputs}
    write_outputs(outputs, generated)
    for stem, contents in rewritten.items():
        write(outputs[f"toybox-{stem}.c"], contents)


if __name__ == "__main__":
    main()
