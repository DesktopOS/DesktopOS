#!/usr/bin/env python3
"""Generate zsh's build headers and DesktopOS-patched source copies."""
# Upstream zsh's embedded C follows its tab-indented style.
# ruff: noqa: E101

import pathlib
import re
import subprocess
import sys

CORE = [
    "builtin",
    "compat",
    "cond",
    "context",
    "exec",
    "glob",
    "hashtable",
    "hashnameddir",
    "hist",
    "init",
    "input",
    "jobs",
    "lex",
    "linklist",
    "loop",
    "math",
    "mem",
    "module",
    "options",
    "params",
    "parse",
    "pattern",
    "prompt",
    "signals",
    "signames",
    "sort",
    "string",
    "subst",
    "text",
    "utils",
    "openssh_bsd_setres_id",
    "main",
]

# The line editor, a separate module (zsh/zle) loaded by name the first time the shell reads a line.
# Its keymap receives the terminal's Delete, Home, End and word-motion bindings; the other sources
# are unmodified upstream.
# This also generates the four lists Src/Zle/zle.mdd builds with sed and the module header
# mkmakemod.sh writes.
ZLE = [
    "zle_bindings",
    "zle_hist",
    "zle_keymap",
    "zle_main",
    "zle_misc",
    "zle_move",
    "zle_params",
    "zle_refresh",
    "zle_thingy",
    "zle_tricky",
    "zle_utils",
    "zle_vi",
    "zle_word",
    "textobjects",
]

# ZLE's completion widget is only the entry point. zsh/complete is the matcher and result engine,
# and zsh/compctl the default command-and-file completion policy it loads by name. compinit's
# function library needs the next four: zsh/computil (_arguments, _describe, _files and the tag
# machinery), zsh/complist (menu selection and colored listings), zsh/parameter (the shell's tables
# as associative arrays, such as $commands and $functions) and zsh/zutil (zstyle and zparseopts).
# zsh/datetime gives the shell the time ($EPOCHSECONDS, $EPOCHREALTIME and strftime) and zsh/regex
# the =~ condition, through the C library's regcomp(). zsh/langinfo is $langinfo, the C library's
# nl_langinfo() as an associative array, which oh-my-zsh reads for the codeset. zsh/system is the
# system calls as builtins (sysread, syswrite, sysopen, sysseek, syserror and zsystem flock) and
# $errnos, the error names by number, which errnames() writes from the C library's errno.h.
# zsh/stat is stat() as a builtin, zstat, and zsh/zselect waits for descriptors to be ready.
# zsh/zleparameter is the line editor's tables as associative arrays, $widgets and $keymaps, which
# add-zle-hook-widget and the plugins that wrap widgets read.
COMPLETE = ["complete", "compcore", "compmatch", "compresult"]
COMPCTL = ["compctl"]
COMPUTIL = ["computil"]
COMPLIST = ["complist"]
PARAMETER = ["parameter"]
ZUTIL = ["zutil"]
DATETIME = ["datetime"]
REGEX = ["regex"]
LANGINFO = ["langinfo"]
SYSTEM = ["system", "errnames"]
STAT = ["stat"]
ZSELECT = ["zselect"]
ZLEPARAMETER = ["zleparameter"]
ZLE_DIRECTORY_SOURCES = ZLE + COMPLETE + COMPCTL + COMPUTIL + COMPLIST + ZLEPARAMETER
MODULE_DIRECTORY_SOURCES = PARAMETER + ZUTIL + DATETIME + REGEX + LANGINFO + SYSTEM + STAT + ZSELECT

# The modules linked in after zsh/main, each with the .mdd that names its dependencies and the
# features that load it, in the order Src/mkbltnmlst.sh registers them.
LINKED_MODULES = [
    ("zsh/zle", "Src/Zle/zle.mdd"),
    ("zsh/complete", "Src/Zle/complete.mdd"),
    ("zsh/compctl", "Src/Zle/compctl.mdd"),
    ("zsh/complist", "Src/Zle/complist.mdd"),
    ("zsh/computil", "Src/Zle/computil.mdd"),
    ("zsh/parameter", "Src/Modules/parameter.mdd"),
    ("zsh/zutil", "Src/Modules/zutil.mdd"),
    ("zsh/datetime", "Src/Modules/datetime.mdd"),
    ("zsh/regex", "Src/Modules/regex.mdd"),
    ("zsh/langinfo", "Src/Modules/langinfo.mdd"),
    ("zsh/system", "Src/Modules/system.mdd"),
    ("zsh/stat", "Src/Modules/stat.mdd"),
    ("zsh/zselect", "Src/Modules/zselect.mdd"),
    ("zsh/zleparameter", "Src/Zle/zleparameter.mdd"),
]

# Features that do not load their module by being used, though its .mdd lists them: zsh/stat's stat,
# which would otherwise run in place of the command of that name.
EXPLICIT_FEATURES = {"b:stat"}


def generate_prototypes(source_root: pathlib.Path, source: pathlib.Path, logical_name: str) -> tuple[str, str]:
    if logical_name in ZLE_DIRECTORY_SOURCES:
        subdirectory = "Src/Zle"
    elif logical_name in MODULE_DIRECTORY_SOURCES:
        subdirectory = "Src/Modules"
    else:
        subdirectory = "Src"
    result = subprocess.run(
        ["awk", "-f", str(source_root / "Src/makepro.awk"), str(source), subdirectory],
        check=True,
        capture_output=True,
        text=True,
    )

    def select(kind: str) -> str:
        lines = ["/* Generated automatically */"]
        lines.extend(line[1:] for line in result.stdout.splitlines() if line.startswith(kind))
        return ("\n".join(lines) + "\n").replace(f"desktop-{logical_name}", logical_name)

    return select("E"), select("L")


def replaced(source: str, old: str, new: str, what: str) -> str:
    """`source` with `old`, which must be there, replaced once by `new`."""
    if old not in source:
        raise RuntimeError(f"zsh {what} no longer has the code this patches")
    return source.replace(old, new, 1)


def patched_exec(source: str) -> str:
    """Start external commands with desktop_zsh_spawn where upstream forks, and keep the shell, which
    nothing forks, out of the code written for the child.

    Everything around the launch is upstream's. A command reaches the child's half of
    execcmd_exec() in the shell itself: its redirections, and the pipe to the next stage, are
    applied to the shell's own descriptors, the child is spawned with them, and fixfds() puts them
    back. The child goes into the job table as a forked one would, and execpline() waits for the job,
    or leaves it in the background, so pipelines, `&`, Ctrl-Z, `fg`, `bg`, `jobs`, `wait` and
    `kill %n` are upstream's own. What upstream forks a copy of the shell for runs here, in the
    shell, to completion, with what a subshell would keep to itself put back afterwards: a subshell,
    a command substitution, and a builtin, function or compound command in the background or before a
    pipe, whose output is held in a file for the next stage, and the command of <(...) or =(...),
    whose output is held in a file for the command that names it. Each but the substitutions joins
    the job as a process that has already ended. >(...), whose command has to run beside the one
    writing to it, is refused. See ports/zsh/README.md.
    """
    desktop_spawn = r"""
#ifdef DESKTOPOS_NATIVE_SPAWN
/*
 * Whether a word holds >(...), whose command reads what another writes as it is written, so needs a
 * copy of the shell running beside it.
 */

/**/
static int
desktop_word_has_output_substitution(char *word)
{
    char *scan;

    if (!word)
	return 0;

    for (scan = word; *scan; scan++) {
	if (*scan == OutangProc && scan[1] == Inpar)
	    return 1;
    }
    return 0;
}

/*
 * Whether every redirection here is one this shell can perform, which is all of them but one to
 * >(...): `> >(cmd)` arrives as a redirection type of its own, and >(...) inside an ordinary
 * redirection's name is the same thing one expansion later. Checked before any is opened.
 */

/**/
static int
desktop_redirection_supported(LinkList redir)
{
    LinkNode node;

    if (!redir)
	return 1;

    for (node = firstnode(redir); node; incnode(node)) {
	Redir fn = (Redir)getdata(node);

	if (fn->type == REDIR_OUTPIPE)
	    return 0;
	if (desktop_word_has_output_substitution(fn->name))
	    return 0;
    }
    return 1;
}

/*
 * What execcmd_exec() puts into the job table once the shell's descriptors are its own again: the
 * process ID of the child execute() started, or the status of a command that ended without a process
 * to wait for. That is one that could not be started, with the status a forked child would have
 * exited with, or one run here in the shell where upstream forks for it, with its own. -1 for none.
 */
static pid_t desktop_spawned;
static int desktop_ended = -1;

/*
 * Process IDs for the commands that ended without a process, counting down from the largest a pid_t
 * holds, which no process here has: kill() of one fails with ESRCH, which killjb() ignores, and no
 * waitpid() returns one.
 */
static pid_t desktop_ended_pid = INT_MAX;

/*
 * The output of a builtin, function or compound command before a pipe, which runs here in the shell
 * where upstream forks for it: an unlinked file in /tmp, which execpline2() gives the next stage in
 * place of the pipe once the command is done. -1 when there is none.
 */
static int desktop_captured = -1;

/**/
static int
desktop_capture_file(void)
{
    static unsigned serial;
    char name[64];
    int fd;

    sprintf(name, "/tmp/zsh-%ld-%u", (long)getpid(), serial++);
    if ((fd = open(name, O_RDWR | O_CREAT | O_EXCL | O_NOCTTY, 0600)) < 0)
	return -1;
    unlink(name);
    return movefd(fd);
}

/* The time from `begin` to `end`. */

static void
desktop_since(struct timeval *into, const struct timeval *begin, const struct timeval *end)
{
    zlong spent = (zlong) (end->tv_sec - begin->tv_sec) * 1000000 + end->tv_usec - begin->tv_usec;

    into->tv_sec = spent / 1000000;
    into->tv_usec = spent % 1000000;
}

/* The processor time the shell and the commands it has collected have had. */

static void
desktop_usage(struct rusage *used)
{
    struct rusage children;

    getrusage(RUSAGE_SELF, used);
    getrusage(RUSAGE_CHILDREN, &children);
    timeradd(&used->ru_utime, &children.ru_utime, &used->ru_utime);
    timeradd(&used->ru_stime, &children.ru_stime, &used->ru_stime);
}

/*
 * The parent's half of execcmd_fork(): the new process joins the job, as one in a pipeline, in the
 * background or alone. A command that ended without a process joins it already ended with the
 * status its child would have had, so that $?, $pipestatus, PIPEFAIL and `wait` see it as they
 * would upstream; desktop_settle() finishes a job of nothing else. One that ran here as a subshell
 * comes with when it began and the processor time there had been by then, for `time`.
 *
 * No prototype from makepro.awk, which would name struct rusage before it is declared.
 */

static void
desktop_join_job(int how, char *text, struct timeval *began, struct rusage *spent)
{
    struct timeval now;
    struct timezone dummy_tz;
    Process pn;
    pid_t pid;

    if (!desktop_spawned && desktop_ended < 0)
	return;

    gettimeofday(&now, &dummy_tz);
    pid = desktop_spawned ? desktop_spawned : desktop_ended_pid--;
    if (how & Z_ASYNC)
	lastpid = (zlong) pid;
    addproc(pid, text, 0, began ? began : &now, -1, -1);
    if (desktop_spawned)
	pipecleanfilelist(jobtab[thisjob].filelist, 1);
    else {
	for (pn = jobtab[thisjob].procs; pn->next; pn = pn->next)
	    ;
	pn->status = (desktop_ended & 0377) << 8;
	pn->endtime = now;
	if (began) {
	    struct rusage used;

	    desktop_usage(&used);
	    desktop_since(&pn->ti.ru_utime, &spent->ru_utime, &used.ru_utime);
	    desktop_since(&pn->ti.ru_stime, &spent->ru_stime, &used.ru_stime);
	}
	/* What the SIGCHLD handler records when it collects a background child. */
	if ((how & (Z_ASYNC | Z_DISOWN)) == Z_ASYNC)
	    addbgstatus(pid, desktop_ended & 0377);
    }
    desktop_spawned = 0;
    desktop_ended = -1;
}

/*
 * A job whose commands have all ended without anything to wait for, because none of them was
 * started, is updated here: no SIGCHLD will arrive to do it.
 */

/**/
static void
desktop_settle(int job)
{
    Process pn;

    if (job < 0 || !jobtab[job].procs)
	return;
    for (pn = jobtab[job].procs; pn; pn = pn->next)
	if (pn->status == SP_RUNNING)
	    return;
    update_job(jobtab + job);
}

/*
 * How many commands are running here as subshells, one inside another (desktop_subshell_enter()).
 * In one, what would end a subshell ends the command instead: see desktop_subshell_exit().
 */
static int desktop_subshells;

/*
 * What a subshell keeps to itself, saved while a command upstream forks one for runs here in the
 * shell instead, and put back once it is done.
 */
struct desktop_subshell {
    int breaks, contflag, retflag, emulation, zleactive;
    struct ttyinfo tty;
    struct timeval began;
    struct rusage spent;
    int numpipestats, pipestats[MAX_PIPESTATS];
    int fds[3], table[3];
    char opts[OPT_SIZE];
    char *pwd, *oldpwd;
};

/*
 * Starts running something here as the subshell upstream forks for it: the working directory, the
 * options, descriptors 0, 1 and 2, $pipestatus and the loop and return flags are saved, to be put
 * back by desktop_subshell_leave(), and parameters declared from here on are local. Job control is
 * off, as in a subshell, so an exit does not stop to warn about jobs.
 *
 * The line editor is not active in it, as entersubsh() makes it not in a forked child, so a widget's
 * $(fc -l) lists history rather than being refused. The terminal settings the shell keeps as its
 * own are saved too: with the editor inactive, a foreground job that ends records the terminal's
 * settings as the shell's (update_job()), which while a widget runs are the editor's raw mode.
 *
 * No prototype from makepro.awk, which would name the struct before it is declared.
 */

static void
desktop_subshell_enter(struct desktop_subshell *saved)
{
    int fd;

    fflush(stdout);
    fflush(stderr);
    for (fd = 0; fd < 3; fd++) {
	saved->table[fd] = fdtable[fd];
	saved->fds[fd] = movefd(dup(fd));
    }
    saved->pwd = ztrdup(pwd);
    saved->oldpwd = ztrdup(oldpwd);
    memcpy(saved->opts, opts, OPT_SIZE);
    saved->numpipestats = numpipestats;
    memcpy(saved->pipestats, pipestats, sizeof(int) * numpipestats);
    saved->breaks = breaks;
    saved->contflag = contflag;
    saved->retflag = retflag;
    saved->emulation = emulation;
    saved->zleactive = zleactive;
    saved->tty = shttyinfo;
    gettimeofday(&saved->began, NULL);
    desktop_usage(&saved->spent);

    opts[MONITOR] = 0;
    opts[USEZLE] = 0;
    zleactive = 0;
    breaks = contflag = retflag = 0;
    desktop_subshells++;
    zsh_subshell++;
    startparamscope();
}

/*
 * Finishes what desktop_subshell_enter() started, and returns the status the subshell would have
 * exited with: that of an exit, or 1 for an error, which ends here rather than in the shell, or
 * otherwise $?.
 *
 * No prototype from makepro.awk, which would name the struct before it is declared.
 */

static int
desktop_subshell_leave(struct desktop_subshell *saved)
{
    int fd, status = lastval;

    if (exit_pending && exit_level >= locallevel) {
	status = exit_val;
	exit_pending = 0;
    }
    if (errflag & ERRFLAG_ERROR) {
	errflag &= ~ERRFLAG_ERROR;
	if (!status)
	    status = 1;
    }
    endparamscope();
    zsh_subshell--;
    desktop_subshells--;
    breaks = saved->breaks;
    contflag = saved->contflag;
    retflag = saved->retflag;

    numpipestats = saved->numpipestats;
    memcpy(pipestats, saved->pipestats, sizeof(int) * numpipestats);
    saved->opts[PRIVILEGED] = opts[PRIVILEGED];
    saved->opts[RESTRICTED] = opts[RESTRICTED];
    memcpy(opts, saved->opts, OPT_SIZE);
    emulation = saved->emulation;
    zleactive = saved->zleactive;
    shttyinfo = saved->tty;

    if (strcmp(pwd, saved->pwd) ||
	(oldpwd && saved->oldpwd && strcmp(oldpwd, saved->oldpwd))) {
	if (strcmp(pwd, saved->pwd) && chdir(unmeta(saved->pwd)) < 0)
	    zwarn("cannot return to %s: %e", saved->pwd, errno);
	zsfree(pwd);
	pwd = saved->pwd;
	zsfree(oldpwd);
	oldpwd = saved->oldpwd;
	set_pwd_env();
    } else {
	zsfree(saved->pwd);
	zsfree(saved->oldpwd);
    }

    fflush(stdout);
    fflush(stderr);
    for (fd = 0; fd < 3; fd++) {
	if (saved->fds[fd] >= 0)
	    redup(saved->fds[fd], fd);
	else
	    zclose(fd);
	fdtable[fd] = saved->table[fd];
    }
    return status;
}

/*
 * Ends the innermost command running as a subshell with `status`, as an exit would end the
 * subshell upstream runs it in: the functions it is in return, and desktop_subshell_leave() takes
 * the status. Zero, doing nothing, outside one, where the caller exits the shell.
 */

/**/
static int
desktop_subshell_exit(int status)
{
    if (!desktop_subshells)
	return 0;
    exit_pending = 1;
    exit_level = locallevel;
    exit_val = status;
    retflag = 1;
    breaks = loops;
    return 1;
}

/*
 * $(...) and `...`, run here in the shell as a subshell (desktop_subshell_enter()). The output goes
 * to an unlinked file in /tmp, as a captured pipeline stage's does, and is read once the command is
 * done.
 */

/**/
static LinkList
desktop_getoutput(Eprog prog, int qt)
{
    struct desktop_subshell saved;
    int held, status;
    LinkList retval;

    cmdoutpid = 0;
    if ((held = desktop_capture_file()) < 0) {
	zerr("cannot hold the output of a command substitution: %e", errno);
	return NULL;
    }

    desktop_subshell_enter(&saved);
    redup(movefd(dup(held)), 1);
    cmdpush(CS_CMDSUBST);
    execode(prog, 1, 0, "cmdsubst");
    cmdpop();
    status = desktop_subshell_leave(&saved);

    lseek(held, 0, SEEK_SET);
    retval = readoutput(held, qt, NULL);
    fdtable[held] = FDT_UNUSED;
    /* readoutput() leaves SIGCHLD held, for the wait upstream makes next, which releases it. */
    child_unblock();
    lastval = cmdoutval = status;
    return retval;
}

/*
 * The command of a process substitution, <(...) or =(...), run here to completion as a subshell
 * (desktop_subshell_enter()), its output going to `fd`. Upstream runs it in a process of its own,
 * so what it leaves in $? and in the status a command of nothing but assignments takes is put back.
 */

/**/
static void
desktop_substitute(Eprog prog, int fd, char *context)
{
    struct desktop_subshell saved;
    int status = lastval, output_status = cmdoutval;

    desktop_subshell_enter(&saved);
    redup(movefd(dup(fd)), 1);
    cmdpush(CS_CMDSUBST);
    execode(prog, 1, 0, context);
    cmdpop();
    (void)desktop_subshell_leave(&saved);
    lastval = status;
    cmdoutval = output_status;
}

/*
 * The file a <(...) or =(...) command's output is left in for the command that names it, as
 * upstream names one for =(...): $TMPPREFIX, six random characters and, if `suffixed`,
 * $TMPSUFFIX, unless that holds a slash. Readable by this user alone. Upstream gives =(...) its
 * suffix by linking a second name to the file, which fails here, where there are no hard links, so
 * the file is made with it. The name goes in `name`, on the heap; the caller adds it to the job's
 * files, which removes it once the job is done.
 */

/**/
static int
desktop_substitution_file(int suffixed, char **name)
{
    char *prefix = getsparam("TMPPREFIX"), *suffix = suffixed ? getsparam("TMPSUFFIX") : NULL;
    int fd, suffix_length = 0;
    mode_t mask;

    if (!prefix)
	prefix = DEFAULT_TMPPREFIX;
    *name = dyncat(unmeta(prefix), "XXXXXX");
    if (suffix && *suffix && !strchr(suffix, '/')) {
	suffix = unmeta(suffix);
	suffix_length = strlen(suffix);
	*name = dyncat(*name, suffix);
    }
    queue_signals();
    mask = umask(0177);
    fd = mkstemps(*name, suffix_length);
    umask(mask);
    unqueue_signals();
    return fd;
}
#endif

"""
    marker = "/**/\nstatic void\nexecute(LinkList args, int flags, int defpath)\n"
    source = replaced(source, marker, desktop_spawn + marker, "exec.c")

    # execpline() waits for the job its stages joined. One with nothing that could be started has
    # nothing to wait for.
    source = replaced(
        source,
        "    execpline2(state, code, how, opipe[0], ipipe[1], last1);\n    pline_level--;",
        "    execpline2(state, code, how, opipe[0], ipipe[1], last1);\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    desktop_settle(thisjob);\n"
        "#endif\n"
        "    pline_level--;",
        "exec.c",
    )

    # A stage run in this shell has finished by the time execcmd_exec() returns, and what it wrote
    # is in desktop_captured, which the next stage reads in place of the pipe: the file takes the
    # pipe's descriptor, which the job's file list closes. Kept per stage, since the command may
    # run pipelines of its own. A stage that was refused stops the pipeline there, as a failed fork
    # does: what was already started is waited for, and nothing more is.
    source = replaced(
        source,
        "\taddfilelist(NULL, pipes[0]);\n\texeccmd_exec(state, &eparams, input, pipes[1], how, 0, pipes[0]);\n"
        "\tzclose(pipes[1]);\n",
        "\taddfilelist(NULL, pipes[0]);\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\tint desktop_outer = desktop_captured;\n"
        "\tdesktop_captured = -1;\n"
        "#endif\n"
        "\texeccmd_exec(state, &eparams, input, pipes[1], how, 0, pipes[0]);\n"
        "\tzclose(pipes[1]);\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\tif (desktop_captured >= 0) {\n"
        "\t    lseek(desktop_captured, 0, SEEK_SET);\n"
        "\t    redup(desktop_captured, pipes[0]);\n"
        "\t}\n"
        "\tdesktop_captured = desktop_outer;\n"
        "\tif (errflag)\n"
        "\t    return;\n"
        "#endif\n",
        "exec.c",
    )

    # And a builtin or function writing to a pipe runs here too, as a subshell, where upstream forks
    # for it.
    source = replaced(
        source,
        "\t    (((is_builtin || is_shfunc) && output) ||",
        "\t    (((is_builtin || is_shfunc) && output\n#ifdef DESKTOPOS_NATIVE_SPAWN\n\t      && 0\n#endif\n\t     ) ||",
        "exec.c",
    )

    # Upstream forks here, before it knows what the command is, for anything in the background or
    # writing to a pipe. Nothing forks: it is decided below, once is_cursh says whether the command
    # is a program to start or something this shell runs as a subshell.
    source = replaced(
        source,
        "    if ((how & Z_ASYNC) || output ||\n\t(last1 == 2 && input && EMULATION(EMULATE_SH))) {",
        "    if (((how & Z_ASYNC) || output ||\n\t(last1 == 2 && input && EMULATION(EMULATE_SH)))\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "        && 0\n"
        "#endif\n"
        "        ) {",
        "exec.c",
    )

    # What upstream forks a copy of the shell for, once it knows what the command is, runs here as a
    # subshell would (desktop_subshell_enter()): a subshell itself, and a builtin, function or
    # compound command in the background or before a pipe, its output held for the next stage
    # (desktop_captured). Until it is done, the job it will join is kept: it is list_pipe_job, which
    # execcursh() and execshfunc() leave alone although it has no process yet, and STAT_NOPRINT, so
    # that `wait` inside does not wait for it. At done: below, it joins the job as a process that
    # has already ended.
    source = replaced(
        source,
        "    LinkList preargs;\n\n    doneps4 = 0;",
        "    LinkList preargs;\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    struct desktop_subshell desktop_saved;\n"
        "    int desktop_contained = 0, desktop_list_pipe_job = 0, desktop_noprint = 0;\n"
        "#endif\n\n"
        "    doneps4 = 0;",
        "exec.c",
    )
    source = replaced(
        source,
        "    /* This is nonzero if the command is a current shell procedure? */\n"
        "    is_cursh = (is_builtin || is_shfunc || nullexec || type >= WC_CURSH);",
        "    /* This is nonzero if the command is a current shell procedure? */\n"
        "    is_cursh = (is_builtin || is_shfunc || nullexec || type >= WC_CURSH);\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    if (!desktop_redirection_supported(redir)) {\n"
        '        zerr("process substitution >(...) is not supported");\n'
        "        lastval = 1;\n"
        "        return;\n"
        "    }\n"
        "    if (type == WC_SUBSH || (is_cursh && ((how & Z_ASYNC) || output))) {\n"
        "        if (output) {\n"
        "            int held = desktop_capture_file();\n"
        "            if (held < 0) {\n"
        '                zerr("cannot hold this command\'s output for the next stage: %e", errno);\n'
        "                lastval = 1;\n"
        "                return;\n"
        "            }\n"
        "            output = movefd(dup(held));\n"
        "            desktop_captured = held;\n"
        "        }\n"
        "        is_cursh = desktop_contained = 1;\n"
        "        desktop_list_pipe_job = list_pipe_job;\n"
        "        list_pipe_job = thisjob;\n"
        "        desktop_noprint = jobtab[thisjob].stat & STAT_NOPRINT;\n"
        "        jobtab[thisjob].stat |= STAT_NOPRINT;\n"
        "        desktop_subshell_enter(&desktop_saved);\n"
        "    }\n"
        "#endif",
        "exec.c",
    )
    # Upstream marks the job of a command that runs in the shell as such, which makes the shell's own
    # status the job's last. A command run as a subshell is a process of the job instead.
    source = replaced(
        source,
        "\t    jobtab[thisjob].stat |= STAT_CURSH;\n\t    if (!jobtab[thisjob].procs)\n"
        "\t\tjobtab[thisjob].stat |= STAT_NOPRINT;\n\t    if (is_builtin)\n"
        "\t\tjobtab[thisjob].stat |= STAT_BUILTIN;\n\t} else {",
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\t    if (!desktop_contained) {\n"
        "#endif\n"
        "\t    jobtab[thisjob].stat |= STAT_CURSH;\n\t    if (!jobtab[thisjob].procs)\n"
        "\t\tjobtab[thisjob].stat |= STAT_NOPRINT;\n\t    if (is_builtin)\n"
        "\t\tjobtab[thisjob].stat |= STAT_BUILTIN;\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\t    }\n"
        "#endif\n"
        "\t} else {",
        "exec.c",
    )
    # A subshell's list, which upstream runs in the forked child and exits, runs here as execcursh()
    # runs a { ... } list, to return to the shell.
    source = replaced(
        source,
        "\t\tlist_pipe = 0;\n\t\tpipecleanfilelist(filelist, 0);\n"
        "\t\t/* If we're forked (and we should be), no need to return */\n"
        '\t\tDPUTS(last1 != 1 && !forked, "BUG: not exiting?");\n'
        '\t\tDPUTS(type != WC_SUBSH, "Not sure what we\'re doing.");\n'
        "\t\t/* Skip word only used for try/always blocks */\n"
        "\t\tstate->pc++;\n\t\texeclist(state, 0, 1);",
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\t\tWordcode end = state->pc + WC_SUBSH_SKIP(state->pc[-1]);\n"
        "\t\tstate->pc++;\n"
        "\t\tcmdpush(CS_SUBSH);\n"
        "\t\texeclist(state, 1, 0);\n"
        "\t\tcmdpop();\n"
        "\t\tstate->pc = end;\n"
        "#else\n"
        "\t\tlist_pipe = 0;\n\t\tpipecleanfilelist(filelist, 0);\n"
        "\t\t/* If we're forked (and we should be), no need to return */\n"
        '\t\tDPUTS(last1 != 1 && !forked, "BUG: not exiting?");\n'
        '\t\tDPUTS(type != WC_SUBSH, "Not sure what we\'re doing.");\n'
        "\t\t/* Skip word only used for try/always blocks */\n"
        "\t\tstate->pc++;\n\t\texeclist(state, 0, 1);\n"
        "#endif",
        "exec.c",
    )
    # Every way out of a command run as a subshell comes here, its redirections already undone. An
    # error, a redirection's included, ended the subshell, not the shell.
    source = replaced(
        source,
        " done:\n    if (isset(POSIXBUILTINS) &&",
        " done:\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    if (desktop_contained) {\n"
        "\tdesktop_ended = lastval = desktop_subshell_leave(&desktop_saved);\n"
        "\tredir_err = 0;\n"
        "\tlist_pipe_job = desktop_list_pipe_job;\n"
        "\tjobtab[thisjob].stat = (jobtab[thisjob].stat & ~STAT_NOPRINT) | desktop_noprint;\n"
        "\tdesktop_join_job(how, text, &desktop_saved.began, &desktop_saved.spent);\n"
        "    }\n"
        "#endif\n"
        "    if (isset(POSIXBUILTINS) &&",
        "exec.c",
    )
    source = replaced(
        source,
        "     (!is_cursh && (last1 != 1 || nsigtrapped || havefiles() ||\n\t\t\t    fdtable_flocks)))) {",
        "     (!is_cursh && (last1 != 1 || nsigtrapped || havefiles() ||\n"
        "\t\t\t    fdtable_flocks)\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "                      && 0\n"
        "#endif\n"
        "                      ))) {",
        "exec.c",
    )
    # The exec upstream makes from a forked child, made from the shell instead. A command that is
    # not found is a warning rather than zerr(), which would set errflag and abandon the rest of the
    # list; upstream reports it from the child, which exits 127, and the shell carries on.
    source = replaced(
        source,
        "    if (flags & BINF_CLEARENV)\n\tnewenvp = blank_env;\n\n"
        "    /*\n     * Note that we don't close fd's attached to process substitution",
        "    if (flags & BINF_CLEARENV)\n\tnewenvp = blank_env;\n\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    {\n"
        "        char *command = findcmd(arg0, 1, defpath);\n"
        "        int error = 0;\n"
        "        fflush(stdout);\n"
        "        fflush(stderr);\n"
        "        if (!command) {\n"
        '            zwarn("command not found: %s", arg0);\n'
        "            desktop_ended = 127;\n"
        "            return;\n"
        "        }\n"
        "        for (pp = argv; *pp; pp++)\n"
        "            unmetafy(*pp, NULL);\n"
        "        desktop_spawned = desktop_zsh_spawn(unmeta(command), argv,\n"
        "                                            newenvp ? newenvp : environ, &error);\n"
        "        if (desktop_spawned < 0) {\n"
        "            desktop_spawned = 0;\n"
        '            zwarn("%e: %s", error, arg0);\n'
        "            desktop_ended = (error == EACCES) ? 126 : 127;\n"
        "        }\n"
        "        return;\n"
        "    }\n"
        "#endif\n\n"
        "    /*\n     * Note that we don't close fd's attached to process substitution",
        "exec.c",
    )
    source = replaced(
        source,
        "\t\t    if (forked)\n\t\t\taddflags |= ADDVAR_RESTORE;",
        "\t\t    if (forked\n#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "                        || 1\n#endif\n                    )\n"
        "\t\t\taddflags |= ADDVAR_RESTORE;",
        "exec.c",
    )
    source = replaced(
        source,
        "\t} else {\n\t    if (!subsh) {",
        "\t} else {\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "            LinkList desktop_restorelist = 0, desktop_removelist = 0;\n"
        "            if (varspc)\n"
        "                save_params(state, varspc, &desktop_restorelist,\n"
        "                            &desktop_removelist);\n"
        "#endif\n"
        "\t    if (!subsh) {",
        "exec.c",
    )
    source = replaced(
        source,
        '\t\tif (!forked)\n\t\t    setiparam("SHLVL", --shlvl);',
        '#ifndef DESKTOPOS_NATIVE_SPAWN\n\t\tif (!forked)\n\t\t    setiparam("SHLVL", --shlvl);\n#endif',
        "exec.c",
    )
    # entersubsh() is called after fork, just before a process becomes the command: it resets signal handlers, gives up
    # the terminal's process group, closes saved descriptors, and clears opts[USEZLE] and zleactive, since a process
    # about to exec() needs no line editor. Upstream only reaches it in a process that will not return.
    #
    # Nothing forks or execs here, so the interactive shell would do this to itself and never recover: the first
    # external command would clear USEZLE permanently, after which inputline() reads lines directly from the terminal.
    # The shell keeps working but loses its editor, which `echo $-` shows by dropping its Z.
    source = replaced(
        source,
        "\t\tflags |= ESUB_REVERTPGRP;\n\t    entersubsh(flags, NULL);",
        "\t\tflags |= ESUB_REVERTPGRP;\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\t    (void)flags;\n"
        "#else\n"
        "\t    entersubsh(flags, NULL);\n"
        "#endif",
        "exec.c",
    )

    # closem() closes every internal descriptor, including SHTTY (`if (i == SHTTY) SHTTY = -1`). Upstream only reaches
    # this in a forked child, where that is intended. Here there is no fork, so it would close the shell's own
    # descriptors and lose the terminal on the first external command: no tcsetattr, no line editor, and prompts written
    # directly to descriptor 2 by the fallback reader. The builtin branch a few hundred lines above already guards the
    # same call with `if (forked)`, as this does. A child is given descriptors 0, 1 and 2 and nothing else, so the call
    # never did anything for them.
    source = replaced(
        source,
        "\t\tclosem(FDT_INTERNAL, 0);\n\t\tif (coprocin != -1) {",
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\t\tif (forked)\n"
        "#endif\n"
        "\t\t    closem(FDT_INTERNAL, 0);\n"
        "\t\tif (coprocin != -1) {",
        "exec.c",
    )
    # `exec < file` in an interactive shell makes init_io() redetermine its terminal, reopening /dev/tty and
    # reconsidering SHTTY. This shell has one terminal, taken from the descriptor it was given, and gains nothing by
    # checking again.
    source = replaced(
        source,
        "\t\tif (nullexec == 1 && fn->fd1 == 0 && !fn->varid &&\n"
        "\t\t    isset(SHINSTDIN) && interact && !zleactive)\n"
        "\t\t    init_io(NULL);",
        "#ifndef DESKTOPOS_NATIVE_SPAWN\n"
        "\t\tif (nullexec == 1 && fn->fd1 == 0 && !fn->varid &&\n"
        "\t\t    isset(SHINSTDIN) && interact && !zleactive)\n"
        "\t\t    init_io(NULL);\n"
        "#endif",
        "exec.c",
    )
    # Here-documents and here-strings are bytes a program reads once. Upstream writes them to a temporary file, opens
    # and unlinks it, which needs a writable temporary directory. So the bytes go into their own in-memory descriptor
    # instead; see openMemory in <base/files.h>.
    marker = (
        "    if (!(fn->flags & REDIRF_FROM_HEREDOC))\n"
        "\tt[len++] = '\\n';\n"
        "    if ((fd = gettempfile(NULL, 1, &s)) < 0)\n"
        "\treturn -1;\n"
        "    write_loop(fd, t, len);\n"
        "    close(fd);\n"
        "    fd = open(s, O_RDONLY | O_NOCTTY);\n"
        "    unlink(s);\n"
        "    return fd;"
    )
    source = replaced(
        source,
        marker,
        "    if (!(fn->flags & REDIRF_FROM_HEREDOC))\n"
        "\tt[len++] = '\\n';\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    (void)s;\n"
        "    return desktop_zsh_here_descriptor(t, (size_t)len);\n"
        "#else\n"
        "    if ((fd = gettempfile(NULL, 1, &s)) < 0)\n"
        "\treturn -1;\n"
        "    write_loop(fd, t, len);\n"
        "    close(fd);\n"
        "    fd = open(s, O_RDONLY | O_NOCTTY);\n"
        "    unlink(s);\n"
        "    return fd;\n"
        "#endif",
        "exec.c",
    )

    source = replaced(
        source,
        "\t\texecute(args, cflags, use_defpath);\n\t    } else",
        "\t\texecute(args, cflags, use_defpath);\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "                desktop_join_job(how, text, NULL, NULL);\n"
        "                if (desktop_restorelist)\n"
        "                    restore_params(desktop_restorelist, desktop_removelist);\n"
        "#endif\n"
        "\t    } else",
        "exec.c",
    )
    # A command substitution runs here in the shell (desktop_getoutput), where upstream forks.
    source = replaced(
        source,
        "    if (mpipe(pipes) < 0) {\n\terrflag |= ERRFLAG_ERROR;\n\tcmdoutpid = 0;\n\treturn NULL;\n    }\n"
        "    child_block();\n    cmdoutval = 0;",
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    (void)pipes;\n"
        "    (void)pid;\n"
        "    return desktop_getoutput(prog, qt);\n"
        "#endif\n"
        "    if (mpipe(pipes) < 0) {\n\terrflag |= ERRFLAG_ERROR;\n\tcmdoutpid = 0;\n\treturn NULL;\n    }\n"
        "    child_block();\n    cmdoutval = 0;",
        "exec.c",
    )

    # =(...) runs here in the shell too, as a subshell (desktop_substitute), with its output going to
    # the file upstream names for it, which desktop_substitution_file makes: gettempname() calls
    # mktemp(), which the C library does not have.
    source = replaced(
        source,
        "    if (!(nam = gettempname(NULL, 1)))\n\treturn NULL;\n\n"
        "    if ((s = simple_redir_name(prog, REDIR_HERESTR))) {",
        "#ifndef DESKTOPOS_NATIVE_SPAWN\n"
        "    if (!(nam = gettempname(NULL, 1)))\n\treturn NULL;\n"
        "#endif\n\n"
        "    if ((s = simple_redir_name(prog, REDIR_HERESTR))) {",
        "exec.c",
    )
    source = replaced(
        source,
        "    if (!s)             /* Unclear why we need to do this before open() */\n",
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    if ((fd = desktop_substitution_file(1, &nam)) < 0) {\n"
        '\tzerr("process substitution failed: %e", errno);\n'
        "\treturn NULL;\n"
        "    }\n"
        "#else\n"
        "    if (!s)             /* Unclear why we need to do this before open() */\n",
        "exec.c",
    )
    source = replaced(
        source,
        "    addfilelist(nam, 0);\n\n    if (s) {\n\t/* optimised here-string */",
        "#endif\n    addfilelist(nam, 0);\n\n    if (s) {\n\t/* optimised here-string */",
        "exec.c",
    )
    source = replaced(
        source,
        "    if ((cmdoutpid = pid = zfork(NULL)) == -1) {\n\t/* fork error */\n\tclose(fd);",
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    (void)pid;\n"
        '    desktop_substitute(prog, fd, "equalsubst");\n'
        "    close(fd);\n"
        "    return nam;\n"
        "#endif\n"
        "    if ((cmdoutpid = pid = zfork(NULL)) == -1) {\n\t/* fork error */\n\tclose(fd);",
        "exec.c",
    )

    # <(...) is =(...) here, without the suffix: the command runs first, and its output is left in a
    # file the job removes, whose name is the word. Upstream's runs beside the command that names it,
    # joined to it by a pipe, which >(...) needs and so is refused.
    source = replaced(
        source,
        "#if !defined(HAVE_FIFOS) && !defined(PATH_DEV_FD)\n"
        '    zerr("doesn\'t look like your system supports FIFOs.");\n'
        "    return NULL;\n#else\n    Eprog prog;\n    int out = *cmd == Inang;",
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    Eprog prog;\n"
        "    char *name;\n"
        "    int fd;\n\n"
        "    if (*cmd != Inang) {\n"
        '\tzerr("process substitution >(...) is not supported");\n'
        "\treturn NULL;\n"
        "    }\n"
        "    if (thisjob == -1) {\n"
        '\tzerr("process substitution %s cannot be used here", cmd);\n'
        "\treturn NULL;\n"
        "    }\n"
        "    if (!(prog = parsecmd(cmd, eptr)))\n"
        "\treturn NULL;\n"
        "    if ((fd = desktop_substitution_file(0, &name)) < 0) {\n"
        '\tzerr("process substitution failed: %e", errno);\n'
        "\treturn NULL;\n"
        "    }\n"
        "    addfilelist(name, 0);\n"
        '    desktop_substitute(prog, fd, "insubst");\n'
        "    close(fd);\n"
        "    return name;\n"
        "#elif !defined(HAVE_FIFOS) && !defined(PATH_DEV_FD)\n"
        '    zerr("doesn\'t look like your system supports FIFOs.");\n'
        "    return NULL;\n#else\n    Eprog prog;\n    int out = *cmd == Inang;",
        "exec.c",
    )

    # And `< <(...)`, a redirection from the file, which is unlinked and given as a descriptor, as a
    # captured pipeline stage's output is (desktop_capture_file).
    source = replaced(
        source,
        '\tzerr("invalid syntax for process substitution in redirection");\n\treturn -1;\n    }\n'
        "    if (mpipe(pipes) < 0)\n\treturn -1;",
        '\tzerr("invalid syntax for process substitution in redirection");\n\treturn -1;\n    }\n'
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    (void)nullexec;\n"
        "    (void)pid;\n"
        "    (void)bgtime;\n"
        "    (void)pipes;\n"
        "    if (!out) {\n"
        '\tzerr("process substitution >(...) is not supported");\n'
        "\treturn -1;\n"
        "    } else {\n"
        "\tint held = desktop_capture_file();\n\n"
        "\tif (held < 0) {\n"
        '\t    zerr("process substitution failed: %e", errno);\n'
        "\t    return -1;\n"
        "\t}\n"
        '\tdesktop_substitute(prog, held, "insubst");\n'
        "\tlseek(held, 0, SEEK_SET);\n"
        "\treturn held;\n"
        "    }\n"
        "#endif\n"
        "    if (mpipe(pipes) < 0)\n\treturn -1;",
        "exec.c",
    )

    # ERR_EXIT and `exec` of a builtin end the process they run in, which for a command substitution
    # would be a subshell upstream and is the shell itself here; they end the substitution instead.
    source = replaced(
        source,
        "\t\tif (errexit) {\n\t\t    if (sigtrapped[SIGEXIT])",
        "\t\tif (errexit\n#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\t\t    && !desktop_subshell_exit(lastval)\n#endif\n"
        "\t\t    ) {\n\t\t    if (sigtrapped[SIGEXIT])",
        "exec.c",
    )
    source = replaced(
        source,
        "\t    if (do_exec) {\n\t\tif (subsh)\n\t\t    _realexit();",
        "\t    if (do_exec\n#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\t\t&& !desktop_subshell_exit(lastval)\n#endif\n"
        "\t\t) {\n\t\tif (subsh)\n\t\t    _realexit();",
        "exec.c",
    )
    return source


def patched_jobs(source: str) -> str:
    """Know which job is in front of the terminal, to hand it the terminal's signals.

    The shell stays its terminal's session (services/terminal.md#interrupts-and-window-changes):
    Ctrl-C, Ctrl-Z and window changes reach the shell, and zsh passes each to the job it is waiting
    for, as a terminal gives them to its foreground process group. There are no process groups: zsh
    keeps one per job upstream, and here signals each of a job's processes instead (see
    patched_signals).
    """
    forward = r"""
#ifdef DESKTOPOS_NATIVE_SPAWN
/* The job zwaitjob() waits for in front of the terminal, or -1. */
static int desktop_foreground_job = -1;

/*
 * Whether a job is in front of the terminal, so that the terminal's signals are its own and not
 * the shell's.
 */

/**/
int
desktop_has_foreground(void)
{
    Job jn;

    if (desktop_foreground_job < 0)
	return 0;
    jn = jobtab + desktop_foreground_job;
    return (jn->stat & STAT_INUSE) && !(jn->stat & (STAT_DONE | STAT_STOPPED)) &&
	hasprocs(desktop_foreground_job);
}

/*
 * Passes a signal from the terminal to the job in front of it. False if there is none, when the
 * signal is the shell's own.
 */

/**/
int
desktop_forward_signal(int sig)
{
    if (!desktop_has_foreground())
	return 0;
    killjb(jobtab + desktop_foreground_job, sig);
    return 1;
}
#endif

"""
    marker = "/*\n * Wait for a job to finish.\n"
    source = replaced(source, marker, forward + marker, "jobs.c")
    source = replaced(
        source,
        "    int q = queue_signal_level();\n    Job jn = jobtab + job;\n\n    child_block();",
        "    int q = queue_signal_level();\n    Job jn = jobtab + job;\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    int desktop_outer = desktop_foreground_job;\n"
        "    if (!wait_cmd)\n"
        "\tdesktop_foreground_job = job;\n"
        "#endif\n\n    child_block();",
        "jobs.c",
    )
    source = replaced(
        source,
        "\t    {\n\t\t/* builtin wait interrupted by trapped signal */\n\t\trestore_queue_signals(q);",
        "\t    {\n\t\t/* builtin wait interrupted by trapped signal */\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\t\tdesktop_foreground_job = desktop_outer;\n"
        "#endif\n"
        "\t\trestore_queue_signals(q);",
        "jobs.c",
    )
    return replaced(
        source,
        "\tpipestats[0] = lastval;\n\tnumpipestats = 1;\n    }\n    restore_queue_signals(q);\n    unqueue_traps();",
        "\tpipestats[0] = lastval;\n\tnumpipestats = 1;\n    }\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    desktop_foreground_job = desktop_outer;\n"
        "#endif\n"
        "    restore_queue_signals(q);\n    unqueue_traps();",
        "jobs.c",
    )


def patched_signals(source: str) -> str:
    """Pass the terminal's signals to the foreground job, and signal a job's processes one by one."""
    # Ctrl-C and Ctrl-Z go to the job zsh waits for, as the terminal would have sent them to its
    # process group; with none, Ctrl-C is the shell's and Ctrl-Z is dropped, as zsh ignores SIGTSTP
    # upstream. A window change is the job's and the shell's both.
    source = replaced(
        source,
        "    switch (sig) {\n    case SIGCHLD:\n\twait_for_processes();\n        break;",
        "    switch (sig) {\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    case SIGTSTP:\n"
        "\t(void)desktop_forward_signal(sig);\n"
        "\tbreak;\n"
        "#endif\n"
        "    case SIGCHLD:\n\twait_for_processes();\n        break;",
        "signals.c",
    )
    source = replaced(
        source,
        "    case SIGINT:\n        if (!handletrap(SIGINT)) {",
        "    case SIGINT:\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\tif (desktop_forward_signal(sig))\n"
        "\t    break;\n"
        "#endif\n"
        "        if (!handletrap(SIGINT)) {",
        "signals.c",
    )
    source = replaced(
        source,
        "    case SIGWINCH:\n        adjustwinsize(1);",
        "    case SIGWINCH:\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\t(void)desktop_forward_signal(sig);\n"
        "#endif\n"
        "        adjustwinsize(1);",
        "signals.c",
    )
    # Waiting for a job, upstream holds SIGINT, which the terminal sent to the job and not the
    # shell. Here the shell is what hears it, to pass on, so a wait for a job in front of the
    # terminal lets it through.
    source = replaced(
        source,
        "    if (!(wait_cmd || isset(TRAPSASYNC) ||\n\t  (sigtrapped[SIGINT] & ~ZSIG_IGNORED)))",
        "    if (!(wait_cmd || isset(TRAPSASYNC) ||\n\t  (sigtrapped[SIGINT] & ~ZSIG_IGNORED)\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\t  || desktop_has_foreground()\n"
        "#endif\n"
        "\t  ))",
        "signals.c",
    )
    # killpg() of a job's group leader reaches the leader alone, each process being its own group,
    # so a job's processes are signalled one by one, as upstream does without job control. A job
    # continued is running again, as killjb() records upstream when it signals the group.
    source = replaced(
        source,
        "    if (jobbing) {\n        if (jn->stat & STAT_SUPERJOB) {",
        "    if (jobbing\n#ifdef DESKTOPOS_NATIVE_SPAWN\n\t&& 0\n#endif\n\t) {\n"
        "        if (jn->stat & STAT_SUPERJOB) {",
        "signals.c",
    )
    loop_end = "\t    if ((err = kill(pn->pid, sig)) == -1 && errno != ESRCH && sig != 0)\n\t\treturn -1;\n\t}\n    }\n"
    return replaced(
        source,
        loop_end + "    return err;",
        loop_end + "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    if (sig == SIGCONT)\n"
        "\tmakerunning(jn);\n"
        "#endif\n"
        "    return err;",
        "signals.c",
    )


def patched_init(source: str) -> str:
    """Apply the process-model differences the shell core needs on DesktopOS."""
    # MULTIOS makes `cmd > a > b` write to both, which zsh implements by forking a tee. Nothing forks here, so the
    # option is turned off after argument parsing sets the emulation that would enable it, and the last redirection
    # wins, as in other shells. Done here rather than in a startup file, since scripted shells run `zsh -f` and read
    # none.
    #
    # The flush beside it fixes the C library's view of standard output while it is still the shell's original stream.
    # mlibc decides once, on a stream's first use, whether it is seekable, so a shell whose first printf happened under
    # `> file` would later try to seek the terminal and lose everything written to it. See ports/zsh/README.md.
    marker = "    SHTTY = -1;\n    init_io(cmd);"
    if marker not in source:
        raise RuntimeError("zsh init.c no longer starts the way this expects")
    source = source.replace(
        marker,
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    opts[MULTIOS] = 0;\n"
        "    fflush(stdout);\n"
        "    fflush(stderr);\n"
        "#endif\n" + marker,
        1,
    )
    # A job-control shell ignores SIGTSTP, so Ctrl-Z stops its job and not the shell. Here Ctrl-Z
    # reaches only the shell, which passes it to the job (see patched_signals), so it is caught.
    return replaced(
        source,
        "\tsignal_ignore(SIGTTOU);\n\tsignal_ignore(SIGTSTP);",
        "\tsignal_ignore(SIGTTOU);\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\tinstall_handler(SIGTSTP);\n"
        "#else\n"
        "\tsignal_ignore(SIGTSTP);\n"
        "#endif",
        "init.c",
    )


def patched_zle_keymap(source: str) -> str:
    marker = "    /* emacs mode: ^X sequences */"
    if marker not in source:
        raise RuntimeError("zsh zle_keymap.c no longer has the key binding insertion point")
    binding = (
        "    /* The terminal sends CSI 3 ~ for Delete in raw mode. */\n"
        r'    bindkey(emap, "\33[3~", refthingy(t_deletechar), NULL);' + "\n"
        r'    bindkey(vmap, "\33[3~", refthingy(t_deletechar), NULL);' + "\n"
        r'    bindkey(amap, "\33[3~", refthingy(t_deletechar), NULL);' + "\n"
        "    /* And CSI H and CSI F for Home and End, which upstream leaves to a startup file. */\n"
        r'    bindkey(emap, "\33[H", refthingy(t_beginningofline), NULL);' + "\n"
        r'    bindkey(emap, "\33[F", refthingy(t_endofline), NULL);' + "\n"
        r'    bindkey(vmap, "\33[H", refthingy(t_beginningofline), NULL);' + "\n"
        r'    bindkey(vmap, "\33[F", refthingy(t_endofline), NULL);' + "\n"
        r'    bindkey(amap, "\33[H", refthingy(t_vibeginningofline), NULL);' + "\n"
        r'    bindkey(amap, "\33[F", refthingy(t_viendofline), NULL);' + "\n"
        "    /* To the start of a word and the end of the next: Alt and an arrow, as on a Mac, or\n"
        "     * Control and one, as on a PC. Delete with either deletes to the end of the next word,\n"
        "     * and Alt and Backspace to the start of one, as M-DEL already does in emap. */\n"
        + "".join(
            f'    bindkey({keymap}, "\\33[1;{modifier}{key}", refthingy({widget}), NULL);\n'
            for keymap, left, right in (
                ("emap", "t_backwardword", "t_emacsforwardword"),
                ("vmap", "t_backwardword", "t_emacsforwardword"),
                ("amap", "t_vibackwardword", "t_viforwardword"),
            )
            for modifier in ("3", "5")
            for key, widget in (("D", left), ("C", right))
        )
        + "".join(
            f'    bindkey({keymap}, "\\33[3;{modifier}~", refthingy(t_killword), NULL);\n'
            for keymap in ("emap", "vmap", "amap")
            for modifier in ("3", "5")
        )
        + r'    bindkey(vmap, "\33\177", refthingy(t_backwardkillword), NULL);'
        + "\n"
        + "\n"
    )
    return source.replace(marker, binding + marker, 1)


def internal_widgets(source_root: pathlib.Path) -> list[tuple[str, str, str]]:
    """The name, function and flags of every widget built into the editor."""
    entries = []
    for line in (source_root / "Src/Zle/iwidgets.list").read_text().splitlines():
        line = re.sub("#.*", "", line).strip()
        if not line:
            continue
        matched = re.match(r'^"([^"]*)" *, *([^ ,]*) *, *(.*)$', line)
        if not matched:
            raise SystemExit(f"iwidgets.list has a line nothing understands: {line}")
        entries.append((matched.group(1), matched.group(2), matched.group(3).strip()))
    return entries


def thingies_list(entries: list[tuple[str, str, str]]) -> str:
    """One thingy per widget, plus an immortal `.name` thingy for each."""
    lines = [
        "/** thingies.list                            **/",
        "/** thingy structures for the known thingies **/",
        "",
        '/* format: T("name", TH_FLAGS, w_widget, t_nextthingy) */',
        "",
    ]
    lines.extend(f'T("{name}", 0, w_{bare(name)}, t_D{bare(name)})' for name, _, _ in entries)
    lines.extend(f'T(".{name}", TH_IMMORTAL, w_{bare(name)}, t_{bare(name)})' for name, _, _ in entries)
    return "\n".join(lines) + "\n"


def widgets_list(entries: list[tuple[str, str, str]]) -> str:
    lines = [
        "/** widgets.list                               **/",
        "/** widget structures for the internal widgets **/",
        "",
        "/* format: W(ZLE_FLAGS, t_firstname, functionname) */",
        "",
    ]
    lines.extend(f"W({flags}, t_{bare(name)}, {function})" for name, function, flags in entries)
    return "\n".join(lines) + "\n"


def bare(name: str) -> str:
    """A widget's C name: the canonical name without hyphens."""
    return name.replace("-", "")


def indices(title: str, index: str, pointer: str, table: str, count: str, names: list[str]) -> str:
    """An enum of indices into a table, and a macro per entry referring to it. Both headers below are this, over the
    same list in the order the list file holds it.
    """
    lines = [f"/** {title} **/", "", "enum {"]
    for name in names:
        lines.append(f"    {index}{name},")
        lines.append(f"#define {pointer}{name} (&{table}[{index}{name}])")
    lines.append(f"    {count}")
    lines.append("};")
    return "\n".join(lines) + "\n"


def zle_things_header(entries: list[tuple[str, str, str]]) -> str:
    names = [bare(name) for name, _, _ in entries] + [f"D{bare(name)}" for name, _, _ in entries]
    return indices(
        "zle_things.h -- indices of and pointers to known thingies",
        "z_",
        "t_",
        "thingies",
        "ZLE_BUILTIN_THINGY_COUNT",
        names,
    )


def zle_widget_header(entries: list[tuple[str, str, str]]) -> str:
    return indices(
        "zle_widget.h -- indices of and pointers to internal widgets",
        "wi_",
        "w_",
        "widgets",
        "ZLE_BUILTIN_WIDGET_COUNT",
        [bare(name) for name, _, _ in entries],
    )


def zle_module_header() -> str:
    """What Src/mkmakemod.sh writes for a module: its entry points, dependencies, and the prototypes of everything in
    it.
    """
    epros = "\n".join(f'# include "{name}.epro"' for name in ZLE)
    return f"""#ifndef have_zshQszle_module
#define have_zshQszle_module

# ifndef IMPORTING_MODULE_zshQszle
#  define boot_ boot_zshQszle
#  define cleanup_ cleanup_zshQszle
#  define features_ features_zshQszle
#  define enables_ enables_zshQszle
#  define setup_ setup_zshQszle
#  define finish_ finish_zshQszle
# endif

/* Module dependencies */
# define IMPORTING_MODULE_zshQsmain 1
# include "zsh.mdh"

/* Extra headers for this module */
# include "zle.h"
# include "zle_things.h"

# undef mod_import_variable
# undef mod_import_function
# define mod_import_function
# define mod_import_variable
{epros}
# undef mod_import_variable
# define mod_import_variable
# ifndef mod_export
#  define mod_export
# endif
#endif
"""


def linked_module_header(
    module: str, sources: list[str], dependencies: list[tuple[str, str]], headers: list[str]
) -> str:
    """Generate the static-module form of the header mkmakemod.sh describes in each .mdd."""
    quoted = module.replace("/", "Qs")
    dependency_includes = "\n".join(
        f'# define IMPORTING_MODULE_{dependency.replace("/", "Qs")} 1\n# include "{header}"'
        for dependency, header in dependencies
    )
    extra_headers = "\n".join(f'# include "{header}"' for header in headers)
    epros = "\n".join(f'# include "{source}.epro"' for source in sources)
    return f"""#ifndef have_{quoted}_module
#define have_{quoted}_module

# ifndef IMPORTING_MODULE_{quoted}
#  define boot_ boot_{quoted}
#  define cleanup_ cleanup_{quoted}
#  define features_ features_{quoted}
#  define enables_ enables_{quoted}
#  define setup_ setup_{quoted}
#  define finish_ finish_{quoted}
# endif

/* Module dependencies */
{dependency_includes}

/* Extra headers for this module */
{extra_headers}

# undef mod_import_variable
# undef mod_import_function
# define mod_import_function
# define mod_import_variable
{epros}
# undef mod_import_variable
# define mod_import_variable
# ifndef mod_export
#  define mod_export
# endif
#endif
"""


def module_header() -> str:
    epros = "\n".join(f'# include "{name}.epro"' for name in CORE[:-1])
    return f"""#ifndef have_zshQsmain_module
#define have_zshQsmain_module
#ifndef IMPORTING_MODULE_zshQsmain
# define boot_ boot_zshQsmain
# define cleanup_ cleanup_zshQsmain
# define features_ features_zshQsmain
# define enables_ enables_zshQsmain
# define setup_ setup_zshQsmain
# define finish_ finish_zshQsmain
#endif
#include "config.h"
#include "zsh_system.h"
#include "zsh.h"
#include "sigcount.h"
#include "signals.h"
#include "prototypes.h"
#include "hashtable.h"
#include "ztype.h"
#undef mod_import_variable
#undef mod_import_function
#define mod_import_function
#define mod_import_variable
{epros}
#undef mod_import_variable
#define mod_import_variable
#ifndef mod_export
# define mod_export
#endif
#endif
"""


def errnames(errno_header: pathlib.Path) -> str:
    """What Src/Modules/errnames1.awk and errnames2.awk make of errno.h: each error's name, indexed
    by its number less one. A number two names share, such as EAGAIN's and EWOULDBLOCK's, takes the
    one defined first, and a number below the largest that no name has is written E<number>."""
    definition = re.compile(r"^[\t ]*#[\t ]*define[\t ]+(E[A-Z0-9]*)[\t ]+(\w+)", re.MULTILINE)
    definitions = definition.findall(errno_header.read_text())
    values = {}
    for name, value in definitions:
        if value.isdigit():
            values[name] = int(value)
    for name, value in definitions:
        if value in values:
            values.setdefault(name, values[value])
    names = {}
    for name, _ in definitions:
        if name in values and 0 < values[name] < 1024:
            names.setdefault(values[name], name)
    count = max(names)
    entries = "".join(f'\t"{names.get(number, f"E{number}")}",\n' for number in range(1, count + 1))
    return (
        f"#define ERRCOUNT\t{count}\n\n"
        '#include "system.mdh"\n\n'
        "/**/\n"
        f"const char *sys_errnames[ERRCOUNT+1] = {{\n{entries}\tNULL\n}};\n"
    )


def quoted_module(module: str) -> str:
    """A module name as a C identifier, as Src/mkbltnmlst.sh spells it."""
    return module.replace("Q", "Qq").replace("_", "Qu").replace("/", "Qs")


def module_description(source_root: pathlib.Path, mdd: str) -> tuple[list[str], list[str]]:
    """The dependencies and autoloading features an .mdd file declares, less EXPLICIT_FEATURES. A
    module that names no dependency depends on zsh/main, as upstream's configure records it."""
    text = (source_root / mdd).read_text()

    def words(key: str) -> list[str]:
        matched = re.search(rf'^{key}="([^"]*)"', text, re.MULTILINE)
        return matched.group(1).split() if matched else []

    features = [feature for feature in words("autofeatures") if feature not in EXPLICIT_FEATURES]
    return words("moddeps") or ["zsh/main"], features


def builtin_modules(source_root: pathlib.Path) -> str:
    """What Src/mkbltnmlst.sh writes: which modules are built in, the features that load each one the
    first time they are used (so `bindkey` loads the line editor and `zstyle` zsh/zutil without a
    zmodload), each module's dependencies, and then the registration of each."""
    lines = ["/* linked-in known module `zsh/main' */"]
    for module, mdd in LINKED_MODULES:
        dependencies, features = module_description(source_root, mdd)
        lines.append(f"/* linked-in known module `{module}' */")
        if features:
            lines.append("  if (EMULATION(EMULATE_ZSH)) {")
            lines.append("    char *features[] = {")
            lines.extend(f'      "{feature}",' for feature in features)
            lines.append("      NULL")
            lines.append("    };")
            lines.append(f'    autofeatures("zsh", "{module}", features, 0, 1);')
            lines.append("  }")
        lines.extend(f'  add_dep("{module}", "{dependency}");' for dependency in dependencies)
    lines.append("")

    for module, mdd in [("zsh/main", None), *LINKED_MODULES]:
        name = quoted_module(module)
        lines.append(f"/* linked-in module `{module}' */")
        if mdd:
            dependencies, _ = module_description(source_root, mdd)
            lines.extend(f"    /* depends on `{dependency}' */" for dependency in dependencies)
        lines.append("{")
        for hook, arguments in (
            ("setup", "Module"),
            ("boot", "Module"),
            ("features", "Module,char***"),
            ("enables", "Module,int**"),
            ("cleanup", "Module"),
            ("finish", "Module"),
        ):
            lines.append(f"    extern int {hook}_{name} ({arguments});")
        lines.append(
            f'    register_module("{module}", setup_{name}, features_{name},\n'
            f"                    enables_{name}, boot_{name}, cleanup_{name},\n"
            f"                    finish_{name});"
        )
        lines.append("}")
    return "\n".join(lines) + "\n"


# The completion functions compinit finds on fpath: the core (Base), those for the shell's own
# syntax (Zsh) and those for the commands of Unix systems (Unix), which include toybox's. The other
# directories describe programs of other systems.
FUNCTION_DIRECTORIES = ["Completion/Base", "Completion/Zsh", "Completion/Unix"]

# Functions of those directories left out: _darcs, the one under the GPL rather than the zsh license, whose terms the
# image would otherwise have to carry.
EXCLUDED_FUNCTIONS = {"_darcs"}

# The completion system's own functions, by upstream's glob in Src/Zle/complete.mdd: compinit and
# the functions it loads, compinstall, and bashcompinit, which runs bash completion scripts.
FUNCTION_FILES = "Completion/*comp*"

# The rest of the function library, which upstream installs with the modules whose .mdd names it:
# the shell's own (Src/zsh.mdd), such as add-zsh-hook, is-at-least, colors, zmv, promptinit and
# vcs_info, the line editor's widgets (Src/Zle/zle.mdd), such as edit-command-line and
# bracketed-paste-magic, and zsh/datetime's calendar (Src/Modules/datetime.mdd).
FUNCTION_LIBRARY = [
    "Functions/Chpwd",
    "Functions/Exceptions",
    "Functions/Math",
    "Functions/Misc",
    "Functions/MIME",
    "Functions/Prompts",
    "Functions/VCS_Info",
    "Functions/VCS_Info/Backends",
    "Functions/Zle",
    "Functions/Calendar",
]


def stage_functions(source_root: pathlib.Path, directory: pathlib.Path, stamp: pathlib.Path) -> None:
    """Copies the functions into one directory, as upstream's install.fns does without
    --enable-function-subdirs, where the image builder installs them as a tree."""
    if directory.exists():
        for stale in directory.iterdir():
            stale.unlink()
    directory.mkdir(parents=True, exist_ok=True)

    sources = sorted(path for path in source_root.glob(FUNCTION_FILES) if path.is_file())
    for group in FUNCTION_DIRECTORIES:
        sources.extend(
            sorted(path for path in (source_root / group).glob("*/_*") if path.name not in EXCLUDED_FUNCTIONS)
        )
    for group in FUNCTION_LIBRARY:
        # As upstream's glob, `Functions/Misc/*`, which leaves out .distfiles.
        sources.extend(
            sorted(path for path in (source_root / group).iterdir() if path.is_file() and path.name[0] != ".")
        )
    names = [source.name for source in sources]
    if len(set(names)) != len(names):
        raise RuntimeError("two zsh functions would be installed under one name")
    for source in sources:
        # install.fns fills in where run-help's pages are. None are installed, so it finds none.
        (directory / source.name).write_text(source.read_text().replace("@runhelpdir@", ""))
    stamp.write_text(f"{len(sources)} functions\n")


def main() -> None:
    if sys.argv[1] == "--functions":
        stage_functions(pathlib.Path(sys.argv[2]), pathlib.Path(sys.argv[3]), pathlib.Path(sys.argv[4]))
        return

    source_root = pathlib.Path(sys.argv[1])
    port_root = pathlib.Path(sys.argv[2])
    errno_header = pathlib.Path(sys.argv[3])
    outputs = {pathlib.Path(value).name: pathlib.Path(value) for value in sys.argv[4:]}

    patched = {}
    for name in ("hashtable", "hashnameddir"):
        patched[name] = (
            (source_root / f"Src/{name}.c").read_text().replace('#include "../config.h"', '#include "config.h"')
        )
    patched["exec"] = patched_exec((source_root / "Src/exec.c").read_text())
    patched["init"] = patched_init((source_root / "Src/init.c").read_text())
    patched["jobs"] = patched_jobs((source_root / "Src/jobs.c").read_text())
    patched["signals"] = patched_signals((source_root / "Src/signals.c").read_text())
    patched["zle_keymap"] = patched_zle_keymap((source_root / "Src/Zle/zle_keymap.c").read_text())

    for name, contents in patched.items():
        outputs[f"desktop-{name}.c"].write_text(contents)

    for name in CORE:
        if name == "signames":
            source = port_root / "signames.c"
        elif name in patched:
            source = outputs[f"desktop-{name}.c"]
        else:
            source = source_root / f"Src/{name}.c"
        exported, local = generate_prototypes(source_root, source, name)
        outputs[f"{name}.epro"].write_text(exported)
        outputs[f"{name}.pro"].write_text(local)

    for name in ZLE:
        source = outputs["desktop-zle_keymap.c"] if name == "zle_keymap" else source_root / f"Src/Zle/{name}.c"
        exported, local = generate_prototypes(source_root, source, name)
        outputs[f"{name}.epro"].write_text(exported)
        outputs[f"{name}.pro"].write_text(local)

    for name in COMPLETE + COMPCTL + COMPUTIL + COMPLIST + ZLEPARAMETER:
        exported, local = generate_prototypes(source_root, source_root / f"Src/Zle/{name}.c", name)
        outputs[f"{name}.epro"].write_text(exported)
        outputs[f"{name}.pro"].write_text(local)

    errnames_source = errnames(errno_header)
    outputs["errnames.c"].write_text(errnames_source)
    outputs["errcount.h"].write_text(errnames_source.splitlines()[0] + "\n")
    for name in MODULE_DIRECTORY_SOURCES:
        source = outputs["errnames.c"] if name == "errnames" else source_root / f"Src/Modules/{name}.c"
        exported, local = generate_prototypes(source_root, source, name)
        outputs[f"{name}.epro"].write_text(exported)
        outputs[f"{name}.pro"].write_text(local)

    widgets = internal_widgets(source_root)
    outputs["thingies.list"].write_text(thingies_list(widgets))
    outputs["widgets.list"].write_text(widgets_list(widgets))
    outputs["zle_things.h"].write_text(zle_things_header(widgets))
    outputs["zle_widget.h"].write_text(zle_widget_header(widgets))
    outputs["zle.mdh"].write_text(zle_module_header())
    outputs["complete.mdh"].write_text(
        linked_module_header("zsh/complete", COMPLETE, [("zsh/zle", "zle.mdh")], ["comp.h"])
    )
    outputs["compctl.mdh"].write_text(
        linked_module_header(
            "zsh/compctl",
            COMPCTL,
            [("zsh/complete", "complete.mdh"), ("zsh/zle", "zle.mdh")],
            ["compctl.h"],
        )
    )

    for module, sources in (("zsh/computil", COMPUTIL), ("zsh/complist", COMPLIST)):
        outputs[f"{sources[0]}.mdh"].write_text(
            linked_module_header(module, sources, [("zsh/complete", "complete.mdh"), ("zsh/zle", "zle.mdh")], [])
        )
    outputs["parameter.mdh"].write_text(linked_module_header("zsh/parameter", PARAMETER, [("zsh/main", "zsh.mdh")], []))
    outputs["zutil.mdh"].write_text(linked_module_header("zsh/zutil", ZUTIL, [("zsh/complete", "complete.mdh")], []))
    for module, sources in (
        ("zsh/datetime", DATETIME),
        ("zsh/regex", REGEX),
        ("zsh/langinfo", LANGINFO),
        ("zsh/stat", STAT),
        ("zsh/zselect", ZSELECT),
    ):
        outputs[f"{sources[0]}.mdh"].write_text(linked_module_header(module, sources, [("zsh/main", "zsh.mdh")], []))
    outputs["system.mdh"].write_text(
        linked_module_header("zsh/system", SYSTEM, [("zsh/main", "zsh.mdh")], ["errcount.h"])
    )
    outputs["zleparameter.mdh"].write_text(
        linked_module_header("zsh/zleparameter", ZLEPARAMETER, [("zsh/zle", "zle.mdh")], [])
    )

    outputs["zsh.mdh"].write_text(module_header())
    outputs["sigcount.h"].write_text("#define SIGCOUNT 31\n")
    outputs["version.h"].write_text('#define ZSH_VERSION "5.9.3"\n')
    outputs["patchlevel.h"].write_text('#define ZSH_PATCHLEVEL "zsh-5.9.3-desktopos"\n')
    # No GLOBAL_ZSHRC: the install has no system-wide startup file, and the user's .zshrc is seeded into the user volume
    # instead. See ports/zsh/README.md.
    # The completion functions are installed in one directory, as upstream's install.fns does, and
    # fpath starts with it. See ports/zsh/README.md#editing-and-completion.
    outputs["zshpaths.h"].write_text(
        '#define MODULE_DIR "/Desktop/Libraries/zsh"\n#define FPATH_DIR "/Desktop/Data/Zsh/Functions"\n'
    )
    # Tells Src/init.c the editor is built in. zleentry() only calls load_module("zsh/zle") when this is defined, so
    # without it the shell builds and registers the module but never uses it.
    outputs["zshxmods.h"].write_text("#define LINKED_XMOD_zshQszle 1\n")
    outputs["zshcurses.h"].write_text("")
    outputs["zshterm.h"].write_text("")
    outputs["bltinmods.list"].write_text(builtin_modules(source_root))


if __name__ == "__main__":
    main()
