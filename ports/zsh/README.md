# Minimal zsh port

DesktopOS builds the zsh 5.9 core as `/Desktop/Apps/zsh`. The generated headers and module
metadata come from `tools/zsh-port.py`, so the target build does not need Autoconf or a runnable
target-side build tool.

The port intentionally targets a small, useful shell. It supports shell syntax, variables,
builtins, functions, `cd`, pathname expansion, sourced scripts, foreground external commands with
arguments, environment variables, standard handles and exit status propagation, and a reduced
form of foreground pipelines.

## Pipelines without `fork()`

A pipeline made entirely of simple external commands is launched directly through the Loader.
Adjacent programs are joined by a user-space `Stream` service with 64 KiB of bounded buffering;
full and empty streams keep the corresponding RPC call pending, which supplies backpressure
without a kernel pipe or a cloned shell. The first stage inherits the shell's input, the last
inherits its output, and stderr is inherited unless `|&` joins it to the next stage.

The shell still performs parameter and pathname expansion before launch. `pipestatus`, `PIPEFAIL`
and `!` reflect every child's result, and a producer whose consumer exits early is terminated with
status 141, the conventional `SIGPIPE`-shaped status even though DesktopOS does not deliver
signals.

This is intentionally smaller than a Unix pipeline. Every stage must be a simple external command;
use an absolute path for a command whose name is also a zsh builtin. Assignments, redirections
other than `|&`, builtins, functions, compound commands, command/process substitutions, background
jobs, coprocesses and timed pipelines are rejected before any stage is launched. Standalone
commands keep the rest of the shell functionality described above.

## The line editor

`zsh/zle` is built as a second linked-in module and is the shell's own, unmodified. So the arrow
keys walk the history and move within the line, `^A` `^E` `^K` `^W` `^U` and the rest of the emacs
keymap work, `bindkey` and `vared` are there, and `vi` mode is a `bindkey -v` away.

What it needs underneath it is `services/terminal.md`: a console that can be read a key at a time
and drawn on out of order. `ports/zsh/termcap.c` is the terminal description, and it answers for
one terminal, named `desktop` -- so `TERM=desktop` is what puts a shell on the editor, and any
other value leaves it reading lines the plain way. That is deliberate: the scripted shells in the
test suite run with `TERM=dumb` and stay byte for byte what they were.

Two things are missing from it and are not bugs. There is no completion system: `zsh/complete`
and the modules around it are a port of their own, and `zleentry` is patched to try `zsh/compctl`
silently rather than complain about it before every prompt. And `^C` does nothing, because nothing
delivers a signal.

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

General redirections, background processes, subshells, job control, signal handling and loadable
modules are outside this port. Attempts to use process constructs that require `fork()` fail with a
shell diagnostic instead of invoking an incomplete compatibility path.
