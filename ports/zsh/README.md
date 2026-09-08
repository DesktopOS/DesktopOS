# Minimal zsh port

DesktopOS builds the zsh 5.9 core as `/Desktop/Apps/zsh`. The generated headers and module
metadata come from `tools/zsh-port.py`, so the target build does not need Autoconf or a runnable
target-side build tool.

The port intentionally targets a small, useful shell. It supports shell syntax, variables,
builtins, functions, `cd`, pathname expansion, sourced scripts, foreground external commands with
arguments, environment variables, standard handles and exit status propagation, redirection, and a
reduced form of foreground pipelines. Its linked-in core completion engine completes commands,
paths, parameters, aliases, builtins and functions from the line editor.

## Redirection

`>`, `>>`, `<`, `<>`, `>|`, `&>`, `n>`, `n>&m` and `>&-` work, for builtins, functions, compound
commands and external commands alike, and they are zsh's own: `movefd` saves the descriptor,
`addfd` and `redup` put the new one over it, and `fixfds` restores it when the command is done.
Nothing forks, so that is the shell's own descriptor table being changed and put back -- which is
also why it works: `library/base-cpp/files.cpp` keeps descriptors 0, 1 and 2 as ordinary entries, so
`dup2` may put a file where standard output was.

An external command is not given descriptors, though. A process is built holding channels -- see
`services/loader/loader.capnp` -- so `ports/zsh/launcher.cpp` asks its own table what descriptors
0, 1 and 2 have become and hands the child the answer: a descriptor that is still one of the
streams this shell was given is that channel, duplicated, and one that is a file is served to the
child as a `Stream` over the descriptor the shell is holding. So the launcher knows nothing about
redirection syntax, and `2>&1`, `>&2` and `exec > file` all reach a child without it.

`exec > file` redirects the shell itself and stays redirected, which is zsh's own behaviour: that
path deliberately does not restore what it saved. It reaches children as well as builtins, because
the launcher asks what descriptor 1 *is* rather than what it was given. `exec 3>&1` first is how to
get back.

Here-documents and here-strings work too, and are the one place the port does something upstream
does not. zsh writes a here-document to a temporary file, opens it and unlinks it. There is no
writable temporary directory here, and `Directory.remove` gives a file's blocks back rather than
waiting for whoever still has it open -- so an unlinked file is not a file. The bytes go into a
descriptor of their own instead, over memory rather than over a volume: `openMemory` in
`<base/files.h>`. Nothing is written to a disk and nothing has to be cleaned up.

Three deliberate differences from a Unix shell:

- **`MULTIOS` is off**, and cannot usefully be turned on. `cmd > a > b` writes to both upstream by
  forking a `tee` between the command and the files. Here the last redirection wins, which is what
  every shell without the option does.
- **`>&-` gives a child a stream that discards** rather than no descriptor at all. POSIX would have
  the child's write fail with `EBADF`; a `Stream` has no way to say that, and one whose writes
  never complete would be worse. The shell's own descriptor really is closed.
- **Process substitution is refused**: `<(...)`, `>(...)` and `=(...)` are a second process joined
  by a pipe, which needs `fork` and a name in the file system for the pipe to have.

## Pipelines without `fork()`

A pipeline made entirely of simple external commands is launched directly through the Loader.
Adjacent programs are joined by a user-space `Stream` service with 64 KiB of bounded buffering;
full and empty streams keep the corresponding RPC call pending, which supplies backpressure
without a kernel pipe or a cloned shell. The first stage inherits the shell's input, the last
inherits its output, and stderr is inherited unless `|&` joins it to the next stage.

The shell still performs parameter and pathname expansion before launch. `pipestatus`, `PIPEFAIL`
and `!` reflect every child's result, and a producer whose consumer exits early is terminated with
status 141, the conventional `SIGPIPE`-shaped status even though nothing here raises `SIGPIPE`.

A stage may redirect, with one rule: the pipe owns the ends it is. The first stage may redirect its
input, the last may redirect its output, any stage may redirect its error or say `2>&1`, and
anything else is refused rather than half done. These are not applied to the shell's descriptors
the way a single command's are -- the shell has not become any of these processes -- so the files
are opened before the first stage starts, held as descriptors of the shell's, served to the child
that asked for them, and closed when every stage has ended.

This is intentionally smaller than a Unix pipeline. Every stage must be a simple external command;
use an absolute path for a command whose name is also a zsh builtin. Assignments, builtins,
functions, compound commands, command/process substitutions, background jobs, coprocesses and
timed pipelines are rejected before any stage is launched. Standalone commands keep the rest of the
shell functionality described above.

## The line editor

`zsh/zle` is built as a second linked-in module and is the shell's own, unmodified. So the arrow
keys walk the history and move within the line, `^A` `^E` `^K` `^W` `^U` and the rest of the emacs
keymap work, `bindkey` and `vared` are there, and `vi` mode is a `bindkey -v` away.

What it needs underneath it is `services/terminal.md`: a console that can be read a key at a time
and drawn on out of order. `ports/zsh/termcap.c` is the terminal description, and it answers for
one terminal, named `xterm-256color` -- so that value of `TERM` is what puts a shell on the editor,
and any other leaves it reading lines the plain way. That is deliberate: the scripted shells in the
test suite run with `TERM=dumb` and stay byte for byte what they were.

`zsh/complete` and `zsh/compctl` are linked in beside ZLE. Its default `expand-or-complete` Tab
binding loads them on the first use and supplies zsh's core command and file completion without
startup-file configuration. The full programmable completion system is deliberately not installed:
there is no `compinit` function tree, `zsh/computil`, `zsh/complist` or `zsh/zleparameter`, so this
does not supply command-specific option and argument descriptions.

### Terminal read events

The screen can change size -- the display driver reads its mode from the device and follows the
window, see `services/terminal.md` -- and zsh finds out the way it does anywhere: its own
`SIGWINCH` handler runs, calls `adjustwinsize`, asks `TIOCGWINSZ` and redraws the line at the new
width. Nothing here is patched to make that happen. The console answers the pending read with a
`windowChanged` event, and
`library/base-cpp/files.cpp` calls the handler zsh registered through `sigaction`, which `library/base` now
keeps rather than discards.

`^C` at a prompt is the other read event. It calls zsh's recorded `SIGINT` handler at the same
synchronous point and returns `EINTR`, so a partial line is abandoned without asynchronous signal
delivery. `sigprocmask` is still not honoured: neither event can arrive anywhere but `read()`.

`^D` needs no event. The console passes byte `0x04` in raw mode, and ZLE already treats it as its
delete widget on a nonempty line and end of input on an empty one.

### Foreground interrupts

Before launching an external command or pipeline, the launcher claims the terminal with a callback
served by zsh's existing port executor. The descriptor used for the claim is zsh's stable `SHTTY`,
not fd 0, so `< file` does not detach the command from keyboard control. The console sends `^C` to
that callback while it is installed.

The launcher keeps every child process handle. On the first interrupt it stops launching stages,
assigns status 130 to stages not yet launched, and nonblockingly terminates every child already
running with status 130. Further interrupts repeat no state transition. The claim is released only
after all child results are collected and before control returns to zsh, so the next `^C` once
again follows the prompt read-event path.

This is hard termination, not `SIGINT`: child handlers do not run and child syscalls do not return
`EINTR`. Builtins, traps during child execution, background jobs and process-group job control are
not part of this first foreground-control contract.

## Where a shell's state lives

`$HOME` is `/Home`, which the namespace serves as a link to a directory on the volume `Boot.json`
names as `homeVolume` -- see `services/vfs/vfs.cpp`. It is the one place on the machine a program
can write that is not somebody else's: `/Desktop` is the install and is sealed as well as mounted
read-only, so a shell that had nowhere else to put a history file put it nowhere.

`.zshrc` is seeded onto that volume when the image is made -- `ports/zsh/zshrc`, placed at
`/Home/.zshrc` -- rather than installed under `/Desktop` as `GLOBAL_ZSHRC`. A startup file is the
user's to edit, so it goes where editing it is possible, and it reaches only shells whose `$HOME`
is `/Home`: the scripted shells in the test suite keep `HOME=/`, find no `.zshrc`, and stay byte
for byte what they were.

What it sets is `HISTFILE`, `HISTSIZE`, `SAVEHIST` and `INC_APPEND_HISTORY`. The last one matters
and is not a preference: it writes each line as it is entered, through `open(O_APPEND)`, so a
history survives a machine that was switched off rather than exited. It also keeps zsh off the
`HIST_SAVE_BY_COPY` path, which writes `$HISTFILE.new` and renames over it.

Background processes, subshells, job control and runtime-loadable module files are outside this
port, and so is signal handling beyond the two synchronous terminal-read compatibility handlers
above. The zsh modules this port uses are linked into its binary. Attempts to use process constructs
that require `fork()` fail with a shell diagnostic instead of invoking an incomplete compatibility
path.
