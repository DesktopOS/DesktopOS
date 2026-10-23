# zsh port

The port installs `/Desktop/Apps/zsh` from the pinned upstream source. Local build
generation in [zsh-port.py](../../tools/zsh-port.py) replaces Autoconf and target-side
build tools. It includes shell syntax, variables, functions, builtins, pathname
expansion, sourced scripts, foreground commands, redirection and restricted pipelines.

## Redirection

Builtins, functions and compound commands use zsh's descriptor save/replace/restore
logic. Descriptors 0–2 are ordinary entries, so `dup2` can redirect them. `exec > file`
keeps the redirection in the shell and affects later children.

[launcher.cpp](launcher.cpp) exports the current descriptors when launching a child.
Inherited streams are duplicated, pipe and pseudoterminal ends are given as they are, and files
and other descriptors are served through Stream connections. Children receive channels and rings,
not a cloned descriptor table.

Here-documents and here-strings use `openMemory` descriptors rather than upstream's
unlinked temporary file, so they need no writable temporary directory.

Differences from upstream behavior:

- `MULTIOS` is off; the last redirection wins instead of spawning a tee process.
- Closing an output descriptor gives a child a discard stream; the shell's own
  descriptor is closed normally.
- Process substitution, subshells and other constructs requiring `fork` are refused.

## Pipelines

Pipelines support simple external commands, connected by
[pipes](../../services/files.md#pipes) the shell creates and hands to the stages, so
the bytes go from one stage to the next without passing through the shell. Stderr is
inherited unless redirected or connected with `|&`. Parameter and pathname expansion
happen before launch; `pipestatus`, `PIPEFAIL` and `!` reflect child results. An
upstream producer whose consumer exits early ends with status 141: its next write raises
`SIGPIPE`, or the launcher terminates it with that status first.

The first stage can redirect input and the last output; any stage can redirect
stderr or use `2>&1`. Conflicting pipe-end redirections are rejected. Files are
opened before launch and served until the children finish; a redirection to a pipe
end, and a pipe the shell itself was started with, are given to the stage as they
are.

Assignments, builtins, functions, compound commands, substitutions, background jobs,
coprocesses and timed pipelines are rejected before any stage starts. Use an absolute
command path when its name would otherwise resolve to a builtin.

## Editing and completion

Linked-in `zsh/zle` provides history navigation, Emacs bindings, `bindkey`, `vared`
and Vi mode. `zsh/complete` and `zsh/compctl` provide basic command, path and shell-name
completion. The terminal's Delete sequence removes the character at the cursor, and Home and End
move to the start and end of the line, in the default Emacs and Vi keymaps. Alt or Control with
Left or Right moves a word back or forward. The full `compinit` tree and supporting modules are not
installed.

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

## Interrupting commands

The shell is its terminal's session, so Ctrl-C, window changes and the window closing reach it as
attention events. While a command runs, the launcher holds `SIGINT`, `SIGWINCH` and `SIGHUP` and
passes each to the command's stages instead of running zsh's handlers; an interrupt also stops
launching further stages, including when it was typed after the line was entered and before the
command started. See
[interrupts and window changes](../../services/terminal.md#interrupts-and-window-changes).

The launcher holds `SIGCHLD` too and posts it to the shell as each stage ends, so zsh's handler
runs once the command is done, as a forking shell's runs while it waits for the job. It finds no
child to reap, since zsh starts none itself, and a `trap` on `CHLD` runs only for background jobs,
which are refused.

The watch ends once child results are collected, before the next prompt, and what arrived after it
ended runs zsh's own handler then. There is no background job control or process-group model, and
a `trap` on these signals does not run while a command does.

## Persistent state

`HOME=/Home` names the Home directory on the configured user volume. The image builder seeds
[zshrc](zshrc) there as `.zshrc`; users can edit it without changing the sealed system
install. It configures `HISTFILE`, `HISTSIZE`, `SAVEHIST` and incremental append history.
History is written as commands are entered, subject to filesystem writeback; it is
not a guarantee of durability after sudden power loss.

Test shells use `HOME=/` and do not read that startup file. Runtime-loadable zsh
modules are unsupported; the selected modules are linked into the binary.
