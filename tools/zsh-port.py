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
COMPLETE = ["complete", "compcore", "compmatch", "compresult"]
COMPCTL = ["compctl"]
COMPUTIL = ["computil"]
COMPLIST = ["complist"]
PARAMETER = ["parameter"]
ZUTIL = ["zutil"]
ZLE_DIRECTORY_SOURCES = ZLE + COMPLETE + COMPCTL + COMPUTIL + COMPLIST
MODULE_DIRECTORY_SOURCES = PARAMETER + ZUTIL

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
]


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


def patched_exec(source: str) -> str:
    desktop_pipeline = r"""
#ifdef DESKTOPOS_NATIVE_SPAWN
/*
 * A DesktopOS pipeline is a set of independently launched external programs joined by Stream
 * services. It deliberately does not enter zsh's job/process machinery: there is no shell clone,
 * no descriptor pipe, and no process group to manufacture. Keeping the collector here means zsh
 * still owns parsing, parameter expansion and pathname generation before C++ is handed argv.
 */

/**/
static int
desktop_word_has_substitution(char *word)
{
    char *scan;

    if (!word)
	return 0;

    for (scan = word; *scan; scan++) {
	if (*scan == Tick || *scan == Qtick)
	    return 1;
	if ((*scan == String || *scan == Qstring) && scan[1] == Inpar)
	    return 1;
	if ((*scan == Inang || *scan == OutangProc ||
	     (scan == word && *scan == Equals)) && scan[1] == Inpar)
	    return 1;
    }
    return 0;
}

/**/
static int
desktop_pipeline_has_substitution(LinkList args)
{
    LinkNode node;

    for (node = firstnode(args); node; incnode(node))
	if (desktop_word_has_substitution((char *)getdata(node)))
	    return 1;
    return 0;
}

/*
 * Whether every redirection here is one this shell can perform on itself.
 *
 * It can perform most of them, and does it upstream's way: open the file, movefd the original out
 * of the way, redup the new one over it, and fixfds it back when the command is done. Nothing
 * forks, so that is the shell's own descriptor table -- and the launcher hands a child whatever
 * descriptors 0, 1 and 2 have become. See ports/zsh/README.md.
 *
 * What it cannot do is process substitution, which is a second process joined by a pipe: `< <(cmd)`
 * and `> >(cmd)` arrive as their own redirection types, and a substitution inside an ordinary
 * redirection's name is the same thing one expansion later.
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

	if (fn->type == REDIR_INPIPE || fn->type == REDIR_OUTPIPE)
	    return 0;
	if (desktop_word_has_substitution(fn->name))
	    return 0;
    }
    return 1;
}

/*
 * Opens what a pipeline stage redirects, before any stage is launched.
 *
 * A stage cannot use addfd() the way a single command does: this runs before the first process
 * starts, so redirecting the shell's own descriptors here would redirect every stage at once and
 * leave them redirected. The files are opened and kept as descriptors of this shell's instead, and
 * the launcher serves each one to the child that asked for it.
 *
 * The pipe owns the ends it is: a stage that is not the first cannot redirect its input, and one
 * that is not the last cannot redirect its output. Everything else is refused rather than half
 * done, which is what the rest of this pipeline model does too.
 */

/**/
static int
desktop_pipeline_open(Execcmd_params eparams, int first, int final,
		      struct desktop_zsh_pipeline_stage *stage)
{
    LinkNode node;

    if (!eparams->redir || empty(eparams->redir))
	return 1;

    for (node = firstnode(eparams->redir); node; incnode(node)) {
	Redir fn = (Redir)getdata(node);
	int *slot = NULL;
	int opened = -1;

	if (fn->varid || desktop_word_has_substitution(fn->name))
	    return 0;

	if (fn->type == REDIR_MERGEOUT) {
	    /* 2>&1, which is what |& becomes: the error follows the output, wherever that is. */
	    if (fn->fd1 != 2 || !fn->name || strcmp(fn->name, "1"))
		return 0;
	    stage->pipe_error = 1;
	    continue;
	}

	if (fn->type == REDIR_HERESTR) {
	    if (fn->fd1 || !first)
		return 0;
	    opened = getherestr(fn);
	    slot = &stage->input;
	} else {
	    if (xpandredir(fn, eparams->redir) || errflag)
		return 0;

	    switch (fn->fd1) {
	    case 0:
		if (!first || (fn->type != REDIR_READ))
		    return 0;
		opened = open(unmeta(fn->name), O_RDONLY | O_NOCTTY);
		slot = &stage->input;
		break;
	    case 1:
		if (!final)
		    return 0;
		slot = &stage->output;
		break;
	    case 2:
		slot = &stage->error;
		break;
	    default:
		return 0;
	    }

	    if (fn->fd1) {
		if (IS_APPEND_REDIR(fn->type))
		    opened = open(unmeta(fn->name),
				  O_WRONLY | O_APPEND | O_CREAT | O_NOCTTY, 0666);
		else if (IS_WRITE_FILE(fn->type))
		    opened = clobber_open(fn);
		else
		    return 0;
	    }
	}

	if (opened < 0) {
	    zwarn("%e: %s", errno, fn->name);
	    return 0;
	}

	/* Last one wins, as it does everywhere else here: MULTIOS is off. */
	if (*slot >= 0)
	    close(*slot);
	*slot = opened;
    }

    return 1;
}

/**/
static void
desktop_pipeline_close(struct desktop_zsh_pipeline_stage *stages, int count)
{
    int index;

    for (index = 0; index < count; index++) {
	if (stages[index].input >= 0)
	    close(stages[index].input);
	if (stages[index].output >= 0)
	    close(stages[index].output);
	if (stages[index].error >= 0)
	    close(stages[index].error);
	stages[index].input = stages[index].output = stages[index].error = -1;
    }
}

/**/
static int
desktop_execpline(Estate state, wordcode code, int how, int slflags)
{
    struct desktop_zsh_pipeline_stage stages[MAX_PIPESTATS];
    struct estate cursor = *state;
    int statuses[MAX_PIPESTATS];
    int count = 0, supported = 1, failure = 1, slot;

    memset(stages, 0, sizeof(stages));
    memset(statuses, 0, sizeof(statuses));
    for (slot = 0; slot < MAX_PIPESTATS; slot++)
	stages[slot].input = stages[slot].output = stages[slot].error = -1;

    if ((how & (Z_ASYNC | Z_DISOWN | Z_TIMED)) || (slflags & WC_SUBLIST_COPROC)) {
	zwarn("background, timed and coprocess pipelines are not supported");
	supported = 0;
    }

    for (;;) {
	struct execcmd_params eparams;
	int final = WC_PIPE_TYPE(code) == WC_PIPE_END;
	Wordcode next = NULL;

	if (!final) {
	    next = cursor.pc + *cursor.pc;
	    ++cursor.pc;
	}
	execcmd_analyse(&cursor, &eparams);

	if (count == MAX_PIPESTATS) {
	    if (supported)
		zwarn("pipeline has more than %d stages", MAX_PIPESTATS);
	    supported = 0;
	} else if (supported) {
	    char *command;
	    char **argument;

	    if (eparams.type != WC_SIMPLE || eparams.varspc) {
		zwarn("pipeline stage %d must be an external command without assignments",
		     count + 1);
		supported = 0;
	    } else if (desktop_pipeline_has_substitution(eparams.args)) {
		zwarn("pipeline stage %d uses a command or process substitution, which is not supported",
		     count + 1);
		supported = 0;
	    } else {
		if (eparams.htok)
		    prefork(eparams.args, 0, NULL);
		if (!errflag && eparams.htok)
		    globlist(eparams.args, 0);

		if (errflag || !eparams.args || empty(eparams.args)) {
		    supported = 0;
		} else {
		    command = (char *)peekfirst(eparams.args);
		    if (shfunctab->getnode(shfunctab, command) ||
			builtintab->getnode(builtintab, command)) {
			zwarn("pipeline stage %d is a shell builtin or function; use an external path",
			     count + 1);
			supported = 0;
		    } else if (!(command = findcmd(command, 1, 0))) {
			zwarn("command not found: %s", (char *)peekfirst(eparams.args));
			statuses[count] = 127;
			failure = 127;
			supported = 0;
		    } else {
			stages[count].arguments = makecline(eparams.args);
			for (argument = (char **)stages[count].arguments; *argument; argument++)
			    unmetafy(*argument, NULL);
			unmetafy(command, NULL);
			stages[count].path = command;

			/* After the command resolves, so a stage that is not going to run
			 * has not already made an empty file out of what it would have
			 * written to. */
			if (!desktop_pipeline_open(&eparams, count == 0, final,
						  &stages[count])) {
			    if (!errflag)
				zwarn("pipeline stage %d has a redirection this shell cannot make in a pipeline",
				     count + 1);
			    supported = 0;
			}
		    }
		}
	    }
	}

	count++;
	if (final)
	    break;
	cursor.pc = next;
	code = *cursor.pc++;
    }

    state->pc = cursor.pc;
    if (count > MAX_PIPESTATS)
	count = MAX_PIPESTATS;

    if (supported) {
	(void)desktop_zsh_launch_pipeline(stages, count, environ, statuses);
	failure = statuses[count - 1];
	if (isset(PIPEFAIL)) {
	    int index;
	    for (index = 0; index < count; index++)
		if (statuses[index])
		    failure = statuses[index];
	}
    } else {
	int index;
	for (index = 0; index < count; index++)
	    statuses[index] = failure;
    }

    desktop_pipeline_close(stages, count);
    memcpy(pipestats, statuses, sizeof(int) * count);
    numpipestats = count;
    lastval = failure;
    if ((slflags & WC_SUBLIST_NOT) && !errflag)
	lastval = !lastval;
    return lastval;
}
#endif

"""
    marker = "/* Execute a pipeline.                                                *\n"
    if marker not in source:
        raise RuntimeError("zsh exec.c no longer has the pipeline insertion point")
    source = source.replace(marker, desktop_pipeline + marker, 1)

    source = source.replace(
        "    else if (slflags & WC_SUBLIST_NOT)\n\tlast1 = 0;",
        "    else if (slflags & WC_SUBLIST_NOT)\n\tlast1 = 0;\n\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    if (WC_PIPE_TYPE(code) == WC_PIPE_MID)\n"
        "        return desktop_execpline(state, code, how, slflags);\n"
        "#endif",
        1,
    )

    source = source.replace(
        "    /* This is nonzero if the command is a current shell procedure? */\n"
        "    is_cursh = (is_builtin || is_shfunc || nullexec || type >= WC_CURSH);",
        "    /* This is nonzero if the command is a current shell procedure? */\n"
        "    is_cursh = (is_builtin || is_shfunc || nullexec || type >= WC_CURSH);\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    if ((how & Z_ASYNC) || input || output || type == WC_SUBSH ||\n"
        "        !desktop_redirection_supported(redir)) {\n"
        '        zerr("background jobs, subshells and process substitution are not supported");\n'
        "        lastval = 1;\n"
        "        return;\n"
        "    }\n"
        "#endif",
    )
    source = source.replace(
        "     (!is_cursh && (last1 != 1 || nsigtrapped || havefiles() ||\n\t\t\t    fdtable_flocks)))) {",
        "     (!is_cursh && (last1 != 1 || nsigtrapped || havefiles() ||\n"
        "\t\t\t    fdtable_flocks)\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "                      && 0\n"
        "#endif\n"
        "                      ))) {",
    )
    # The launch upstream makes from a forked child. A command that is not found is a warning rather than zerr(), which
    # would set errflag and abandon the rest of the list; upstream reports it from the child, which exits 127, and the
    # shell carries on with $? at 127.
    source = source.replace(
        "    if (flags & BINF_CLEARENV)\n\tnewenvp = blank_env;\n\n"
        "    /*\n     * Note that we don't close fd's attached to process substitution",
        "    if (flags & BINF_CLEARENV)\n\tnewenvp = blank_env;\n\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    {\n"
        "        char *command = findcmd(arg0, 1, defpath);\n"
        "        fflush(stdout);\n"
        "        fflush(stderr);\n"
        "        if (!command) {\n"
        '            zwarn("command not found: %s", arg0);\n'
        "            lastval = 127;\n"
        "            return;\n"
        "        }\n"
        "        for (pp = argv; *pp; pp++)\n"
        "            unmetafy(*pp, NULL);\n"
        "        lastval = desktop_zsh_launch(unmeta(command), argv,\n"
        "                                     newenvp ? newenvp : environ);\n"
        "        return;\n"
        "    }\n"
        "#endif\n\n"
        "    /*\n     * Note that we don't close fd's attached to process substitution",
    )
    source = source.replace(
        "\t\t    if (forked)\n\t\t\taddflags |= ADDVAR_RESTORE;",
        "\t\t    if (forked\n#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "                        || 1\n#endif\n                    )\n"
        "\t\t\taddflags |= ADDVAR_RESTORE;",
    )
    source = source.replace(
        "\t} else {\n\t    if (!subsh) {",
        "\t} else {\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "            LinkList desktop_restorelist = 0, desktop_removelist = 0;\n"
        "            if (varspc)\n"
        "                save_params(state, varspc, &desktop_restorelist,\n"
        "                            &desktop_removelist);\n"
        "#endif\n"
        "\t    if (!subsh) {",
    )
    source = source.replace(
        '\t\tif (!forked)\n\t\t    setiparam("SHLVL", --shlvl);',
        '#ifndef DESKTOPOS_NATIVE_SPAWN\n\t\tif (!forked)\n\t\t    setiparam("SHLVL", --shlvl);\n#endif',
    )
    # entersubsh() is called after fork, just before a process becomes the command: it resets signal handlers, gives up
    # the terminal's process group, closes saved descriptors, and clears opts[USEZLE] and zleactive, since a process
    # about to exec() needs no line editor. Upstream only reaches it in a process that will not return.
    #
    # Nothing forks or execs here, so the interactive shell would do this to itself and never recover: the first
    # external command would clear USEZLE permanently, after which inputline() reads lines directly from the terminal.
    # The shell keeps working but loses its editor, which `echo $-` shows by dropping its Z.
    source = source.replace(
        "\t\tflags |= ESUB_REVERTPGRP;\n\t    entersubsh(flags, NULL);",
        "\t\tflags |= ESUB_REVERTPGRP;\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\t    (void)flags;\n"
        "#else\n"
        "\t    entersubsh(flags, NULL);\n"
        "#endif",
    )

    # closem() closes every internal descriptor, including SHTTY (`if (i == SHTTY) SHTTY = -1`). Upstream only reaches
    # this in a forked child, where that is intended. Here there is no fork, so it would close the shell's own
    # descriptors and lose the terminal on the first external command: no tcsetattr, no line editor, and prompts written
    # directly to descriptor 2 by the fallback reader. The builtin branch a few hundred lines above already guards the
    # same call with `if (forked)`, as this does. Children inherit no descriptors here (the Loader is given the streams
    # to pass), so the call never did anything for them.
    source = source.replace(
        "\t\tclosem(FDT_INTERNAL, 0);\n\t\tif (coprocin != -1) {",
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "\t\tif (forked)\n"
        "#endif\n"
        "\t\t    closem(FDT_INTERNAL, 0);\n"
        "\t\tif (coprocin != -1) {",
    )
    # `exec < file` in an interactive shell makes init_io() redetermine its terminal, reopening /dev/tty and
    # reconsidering SHTTY. This shell has one terminal, taken from the descriptor it was given, and gains nothing by
    # checking again.
    source = source.replace(
        "\t\tif (nullexec == 1 && fn->fd1 == 0 &&\n"
        "\t\t    isset(SHINSTDIN) && interact && !zleactive)\n"
        "\t\t    init_io(NULL);",
        "#ifndef DESKTOPOS_NATIVE_SPAWN\n"
        "\t\tif (nullexec == 1 && fn->fd1 == 0 &&\n"
        "\t\t    isset(SHINSTDIN) && interact && !zleactive)\n"
        "\t\t    init_io(NULL);\n"
        "#endif",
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
    if marker not in source:
        raise RuntimeError("zsh exec.c no longer makes a here-document the way this expects")
    source = source.replace(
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
        1,
    )

    source = source.replace(
        "\t\texecute(args, cflags, use_defpath);\n\t    } else",
        "\t\texecute(args, cflags, use_defpath);\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "                if (desktop_restorelist)\n"
        "                    restore_params(desktop_restorelist, desktop_removelist);\n"
        "#endif\n"
        "\t    } else",
    )
    return source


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
    return source.replace(
        marker,
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    opts[MULTIOS] = 0;\n"
        "    fflush(stdout);\n"
        "    fflush(stderr);\n"
        "#endif\n" + marker,
        1,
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
        "    /* A word left and right: Alt and an arrow, as on a Mac, or Control and one, as on a PC. */\n"
        + "".join(
            f'    bindkey({keymap}, "\\33[1;{modifier}{key}", refthingy({widget}), NULL);\n'
            for keymap, left, right in (
                ("emap", "t_backwardword", "t_forwardword"),
                ("vmap", "t_backwardword", "t_forwardword"),
                ("amap", "t_vibackwardword", "t_viforwardword"),
            )
            for modifier in ("3", "5")
            for key, widget in (("D", left), ("C", right))
        )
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


def quoted_module(module: str) -> str:
    """A module name as a C identifier, as Src/mkbltnmlst.sh spells it."""
    return module.replace("Q", "Qq").replace("_", "Qu").replace("/", "Qs")


def module_description(source_root: pathlib.Path, mdd: str) -> tuple[list[str], list[str]]:
    """The dependencies and autoloading features an .mdd file declares. A module that names no
    dependency depends on zsh/main, as upstream's configure records it."""
    text = (source_root / mdd).read_text()

    def words(key: str) -> list[str]:
        matched = re.search(rf'^{key}="([^"]*)"', text, re.MULTILINE)
        return matched.group(1).split() if matched else []

    return words("moddeps") or ["zsh/main"], words("autofeatures")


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
            lines.append(f"    extern int {hook}_{name} _(({arguments}));")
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
FUNCTION_FILES = ["Completion/compinit", "Completion/compaudit", "Completion/compdump", "Completion/compinstall"]


def patched_compdump(source: str) -> str:
    """compdump lists the completion functions already defined with a command substitution of
    `typeset +fm`, which needs a subshell, and so a fork; the $functions table of zsh/parameter
    holds the same names."""
    marker = "$(typeset +fm '_*')"
    if marker not in source:
        raise RuntimeError("zsh compdump no longer lists functions the way this expects")
    return source.replace(marker, "${(k)functions[(I)_*]}", 1)


def stage_functions(source_root: pathlib.Path, directory: pathlib.Path, stamp: pathlib.Path) -> None:
    """Copies the completion functions into one directory, as upstream's install.fns does, where
    the image builder installs them as a tree."""
    if directory.exists():
        for stale in directory.iterdir():
            stale.unlink()
    directory.mkdir(parents=True, exist_ok=True)

    sources = [source_root / name for name in FUNCTION_FILES]
    for group in FUNCTION_DIRECTORIES:
        sources.extend(sorted((source_root / group).glob("*/_*")))
    for source in sources:
        text = source.read_text()
        if source.name == "compdump":
            text = patched_compdump(text)
        (directory / source.name).write_text(text)
    stamp.write_text(f"{len(sources)} functions\n")


def main() -> None:
    if sys.argv[1] == "--functions":
        stage_functions(pathlib.Path(sys.argv[2]), pathlib.Path(sys.argv[3]), pathlib.Path(sys.argv[4]))
        return

    source_root = pathlib.Path(sys.argv[1])
    port_root = pathlib.Path(sys.argv[2])
    outputs = {pathlib.Path(value).name: pathlib.Path(value) for value in sys.argv[3:]}

    patched = {}
    for name in ("hashtable", "hashnameddir"):
        patched[name] = (
            (source_root / f"Src/{name}.c").read_text().replace('#include "../config.h"', '#include "config.h"')
        )
    patched["exec"] = patched_exec((source_root / "Src/exec.c").read_text())
    patched["init"] = patched_init((source_root / "Src/init.c").read_text())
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

    for name in COMPLETE + COMPCTL + COMPUTIL + COMPLIST:
        exported, local = generate_prototypes(source_root, source_root / f"Src/Zle/{name}.c", name)
        outputs[f"{name}.epro"].write_text(exported)
        outputs[f"{name}.pro"].write_text(local)

    for name in PARAMETER + ZUTIL:
        exported, local = generate_prototypes(source_root, source_root / f"Src/Modules/{name}.c", name)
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

    outputs["zsh.mdh"].write_text(module_header())
    outputs["sigcount.h"].write_text("#define SIGCOUNT 31\n")
    outputs["version.h"].write_text('#define ZSH_VERSION "5.9"\n')
    outputs["patchlevel.h"].write_text('#define ZSH_PATCHLEVEL "zsh-5.9-desktopos"\n')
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
