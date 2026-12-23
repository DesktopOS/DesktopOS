# zsh port

The port installs `/Desktop/Tools/zsh` from the pinned upstream source. Local build
generation in [zsh-port.py](../../tools/zsh-port.py) replaces Autoconf and target-side
build tools. It includes shell syntax, variables, functions, builtins, pathname
expansion, sourced scripts, redirection, pipelines, subshells, command and process substitution,
background jobs and job control.

## Starting commands

Nothing forks. An external command reaches the half of `execcmd_exec()` upstream runs in the
forked child, in the shell itself: its redirections, and the pipe to the next stage, are applied to
the shell's own descriptors with zsh's save/replace/restore logic, and at the point of exec
[launcher.cpp](launcher.cpp) starts the program with `base::spawn`, giving it whatever descriptors 0,
1 and 2 are then. The shell's descriptors are put back, and the child joins the job table as a
forked child would, so everything after the launch is upstream's: waiting for the job, `$?`,
`$pipestatus`, job control. A command that cannot be started joins the job already ended with the
status its child would have exited with, 127, or 126 for one the Loader refuses with access
denied, and zsh reports it as a failed exec, such as `zsh: no such file or directory: ./prog`.

What `base::spawn` gives a child is described in [spawn.h](../../user-include/base/spawn.h):
inherited streams are duplicated, pipe and pseudoterminal ends are given as they are, and other
descriptors are served or passed. A relative command name with dot components is resolved by name
first, since the Loader walks none.

## sh

`/Desktop/Tools/sh` is a link to zsh, which `/bin/sh` reaches too. Started under that name, zsh
emulates a POSIX shell, as upstream's `--emulate sh` does. A script starting `#!/bin/sh` runs as a
command, since the Loader starts the interpreter a `#!` line names
([interpreter lines](../../library/loader.md#interpreter-lines)). One without the line is not run
by a shell when named as a command, as upstream's would in a forked copy of itself, so it runs
with `sh script`.

## Redirection

Builtins, functions and compound commands use zsh's descriptor save/replace/restore
logic. Descriptors 0–2 are ordinary entries, so `dup2` can redirect them. `exec > file`
keeps the redirection in the shell and affects later children.

Here-documents and here-strings use `openMemory` descriptors rather than upstream's
unlinked temporary file, so they need no writable temporary directory.

Differences from upstream behavior:

- `MULTIOS` is off; the last redirection wins instead of spawning a tee process.
- A descriptor 0, 1 or 2 closed with `>&-` is `/dev/null` for a child, so its writes are
  discarded rather than failing; the shell's own descriptor is closed normally.
- `< <(cmd)` reads a file that holds what `cmd` wrote, and `> >(cmd)`, or `>(...)` anywhere in a
  redirection, is refused before anything is opened; see
  [Process substitution](#process-substitution).

## Pipelines

Pipelines are upstream's: the stages are started in turn, joined by
[pipes](../../services/files.md#pipes), so the bytes go from one external stage to the next
without passing through the shell. Each stage's redirections apply to it as upstream applies them,
and with `MULTIOS` off a stage redirecting the descriptor its pipe would have used loses the pipe.
An upstream producer whose consumer exits early ends with status 141 when its next write raises
`SIGPIPE`.

As upstream, the last stage runs in the shell when it is a builtin, function or compound command,
so `cmd | read var` sets `var`. One before a pipe, which upstream forks for, runs first, as a
[subshell](#subshells) does here, its output held in an unlinked file in `/tmp`, which the next
stage then reads in place of the pipe. So such a stage does not stream: the next stage starts only
once it is done, and one that never finishes never lets the next start.

## Subshells

What upstream forks a copy of the shell to run, the shell runs itself, to completion, before it
goes on: a subshell, `( ... )`, a command or process substitution, and a builtin, function or
compound command in the background or before a pipe. Each runs as a subshell would, with what a
subshell keeps to itself put back once it is done: the working directory, the options, descriptors
0, 1 and 2, `$pipestatus`, the terminal settings the shell keeps as its own, and parameters it
declares with `typeset` or `local`. The line editor is not active in it, as in a forked child, so a
widget can run `$(fc -l)`, as fzf's Ctrl-R does. An `exit`,
`ERR_EXIT`, `exec` of a builtin, `return`, `break` or error ends it, with its status, rather than
the shell or the loop around it. Anything else it changes stays changed, unlike upstream:
parameters it assigns without declaring them, functions, aliases, traps, the directory stack, and
descriptors above 2. Job control is off while it runs, as in a subshell, and `$ZSH_SUBSHELL` counts
it.

All but command and process substitutions then join their job as a process that has already ended
with that status, under a process ID no process has, counting down from the largest a `pid_t`
holds. So `$?`, `$pipestatus`, `PIPEFAIL` and `wait` see the status as they would a forked child's.
In the background, `$!` names it, but `&` does not let it run beside the shell, which waits for it
as it would for one in the foreground.

### Command substitution

`$(...)` and backquotes run as a subshell does here, with the command's output going to an
unlinked file in `/tmp` that the shell reads once the command is done, so `/tmp` needs room for all
of it. The status is `$?`. `$(< file)` reads the file without running anything, as upstream does.

### Process substitution

`<(...)` and `=(...)` run as a subshell does here, before the command whose word holds them, with
the command's output going to a new file in `/tmp`, named as upstream names one for `=(...)`:
`$TMPPREFIX` followed by six random characters, and for `=(...)` then `$TMPSUFFIX`. The word
becomes the file's name, and the file is removed once the job the word is part of is done, unless
the job is disowned. So `<(...)` behaves as upstream's `=(...)` without the suffix: what reads it
gets a name in `/tmp` rather than in `/dev/fd`, and a file it can seek rather than a pipe.
`< <(...)` redirects from the same file, already unlinked. `=(<<<string)` writes the string without
running anything, as upstream does.

The command has finished before the one that names it starts, so one that never finishes never
lets it start, and `/tmp` needs room for all of its output. Its status is not `$?`, as upstream's
is not.

`>(...)` is refused with an error: its command reads what the other writes as it is written, so it
has to run beside it.

## Editing and completion

Linked-in `zsh/zle` provides history navigation, Emacs bindings, `bindkey`, `vared`
and Vi mode. The terminal's Delete sequence removes the character at the cursor, and Home and End
move to the start and end of the line, in the default Emacs and Vi keymaps. Alt or Control with
Left or Right goes to the start of the word before or the end of the word after, and with Delete
deletes to that end; Alt with Backspace deletes to that start. In Vi command mode Right goes to the
start of the word after instead, as vi's `w` does. `zsh/zleparameter`, also linked in, gives its widgets
and keymaps as `$widgets` and `$keymaps`, which `add-zle-hook-widget` and plugins that wrap
widgets read.

`zsh/complete` and `zsh/compctl` give a shell without `compinit` basic command, path and
shell-name completion. The function-based completion system is installed too: upstream's
`Completion/Base`, `Completion/Zsh` and `Completion/Unix` functions, less `_darcs`, the one
under the GPL, are in `/Desktop/Data/Zsh/Functions`, where `fpath` starts, and the modules they use, `zsh/computil`,
`zsh/complist`, `zsh/parameter` and `zsh/zutil`, are linked in and load the first time one of
their builtins or parameters is used. The system's [zshrc](zshrc) runs `compinit`, which keeps
its dump in `$HOME/.zcompdump`. `bashcompinit`, beside it, defines bash's `complete` and `compgen`
over it, so a bash completion script can register its completions with `compinit`. A completion function that runs a command for its output, through
`$(...)` or `_call_program`, works as any [command substitution](#command-substitution) does,
which is how `_pick_variant` tells GNU tools from others and `_arguments` reads a command's
`--help`.

The rest of upstream's function library is in the same directory, as upstream installs it with the
modules built: the shell's own functions, such as `add-zsh-hook`, `is-at-least`, `colors`, `zmv`,
`promptinit` and `vcs_info`, the line editor's widgets, such as `edit-command-line` and
`bracketed-paste-magic`, and `zsh/datetime`'s calendar. Each is loaded with `autoload`, as upstream.
No help pages are installed for `run-help` to show.

[termcap.c](termcap.c) describes the supported `xterm-256color` subset. `TERM=dumb`
keeps scripted test shells on plain input. See [terminal.md](../../services/terminal.md)
for mode, escape and resize behavior.

ZLE waits for the rest of a key sequence, up to `KEYTIMEOUT`, with `poll`, and reads a
bracketed paste the same way; it turns bracketed paste on at every prompt, so pasted lines
wait for Enter (see [Copy and paste](../../services/terminal.md#copy-and-paste)).

At a prompt, a window change or Ctrl-C reported by a terminal read runs zsh's `SIGWINCH` or
`SIGINT` handler as the read returns `EINTR` (see
[interrupts and window changes](../../services/terminal.md#interrupts-and-window-changes)).
Ctrl-D is a raw byte handled by ZLE.

## Time and regular expressions

`zsh/datetime` and `zsh/regex` are linked in as well. The first gives `$EPOCHSECONDS`,
`$EPOCHREALTIME`, `$epochtime` and the `strftime` builtin, and loads the first time one of them is
used. `strftime -r` parses with the C library's `strptime()`. The second is what `[[ string =~
regex ]]` loads: a POSIX extended regular expression, compiled and matched by the C library's
`regcomp()` and `regexec()`. `zsh/pcre` is not built, so `=~` is an error with `RE_MATCH_PCRE` set.

## Locale and system calls

`zsh/langinfo` is `$langinfo`, the C library's `nl_langinfo()` by item name, so
`$langinfo[CODESET]` is `UTF-8` ([UTF-8 in the C library](../../library/text.md#utf-8-in-the-c-library)).
oh-my-zsh loads it and reads the codeset to decide whether a string needs converting with `iconv`.

`zsh/system` gives the builtins `sysread`, `syswrite`, `sysopen`, `sysseek`, `syserror` and
`zsystem`, and the parameters `$errnos` and `$sysparams`. `zsystem flock` takes an `fcntl` lock,
which the file system keeps as a [byte-range lock](../../services/files.md#byte-range-locks).
`$errnos`, each error's name by number, is generated from the C library's `errno.h` by
[zsh-port.py](../../tools/zsh-port.py), where upstream's makefile runs awk and the preprocessor.

`zsh/stat` gives `zstat`, which reports a file's `stat()`, or a descriptor's `fstat()`, as text, an
array or an associative array. File times are whole seconds. `zsh/zselect` gives `zselect`, which
waits with `select()` for descriptors to be ready, or with none for a time in hundredths of a second.
oh-my-zsh's update check uses both: `zstat` for the age of its lock, and `zselect` for whether
anything has been typed.

Each loads the first time one of its builtins or parameters is used, except `zsystem` and
`$sysparams`, which need `zmodload zsh/system` first, as upstream, and `zsh/stat`'s other name for
`zstat`, `stat`, which needs `zmodload zsh/stat`. Until then `stat` is the command.

## Jobs

The job table is upstream's, and with job control on, as it is in an interactive shell, so are
`&`, `jobs`, `fg`, `bg`, `wait`, `kill %n`, `disown` and the notices of jobs that stop or end.
`kill` with a process ID reaches any program but an essential one, through the Loader, when the
shell has full access, as a Terminal opened from the desktop gives it
([ending a chosen program](../../library/loader.md#ending-a-chosen-program)).
Each child's `SIGCHLD` reaches zsh's handler, which collects it with `waitpid`. A builtin, function
or compound command put in the background runs to completion first, as a
[subshell](#subshells), and its job has ended by the time the shell goes on.

The shell is its terminal's session, so Ctrl-C, Ctrl-Z, window changes and the window closing reach
it as attention events, not the job in front of the terminal (see
[interrupts and window changes](../../services/terminal.md#interrupts-and-window-changes)). While
zsh waits for a foreground job, its handlers pass `SIGINT`, `SIGTSTP` and `SIGWINCH` on to each of
the job's processes, as a terminal gives them to its foreground process group; otherwise Ctrl-C is
the shell's own and Ctrl-Z is dropped. The hang-up is the shell's, which ends it and hangs up its
jobs as upstream's does.

There are no process groups: each process is its own, so zsh signals a job's processes one by one
rather than the group. A job is stopped by the C library suspending each of its processes, which
`SIGTSTP` asks of a child (see `signalChild` in [spawn.h](../../user-include/base/spawn.h)), and
continued by `SIGCONT`; a program's own `SIGTSTP` handler never runs, so a full-screen program is
stopped without restoring the terminal, and zsh puts back its own settings. A background job
shares the terminal with the shell: nothing stops it reading the terminal, as `SIGTTIN` would.

A non-interactive shell catches no `SIGINT`, as upstream, so a script that is a terminal's session
ends at Ctrl-C and leaves the command it was running.

## Persistent state

`HOME=/Home` names the Home directory on the configured user volume. The system's settings,
[zshrc](zshrc), are installed as `/Desktop/Data/Zsh/zshrc`, which zsh does not read on its own. The
image builder seeds [home.zshrc](home.zshrc) into a new user volume as `.zshrc`, and it sources
them; users edit or replace that line without changing the sealed system install. A user volume
made before the system file existed keeps the `.zshrc` it was seeded with.

The system file configures `HISTFILE`, `HISTSIZE`, `SAVEHIST`, incremental append history, the
prompt and `compinit`. Before every prompt it puts the folder of each bundle in `/User/Apps` on the
path, after the system's directories, so an installed bundle's programs run by name from the next
command on; a shell that does not source the file finds them only by their paths, since zsh
searches the path itself and never asks the Loader to
[resolve a name](../../library/loader.md#application-bundles). The file also tells the terminal
what the shell is doing, which the Terminal uses for
[shell integration](../../services/terminal.md#shell-integration): OSC 7 for the working directory
and OSC 133 for each prompt, command and exit status. History is written as commands are entered, subject to filesystem
writeback; it is not a guarantee of durability after sudden power loss.

Test shells use `HOME=/` and read neither startup file. The modules named above are linked
into the binary; none are installed to be loaded at run time.
