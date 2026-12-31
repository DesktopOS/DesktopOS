# Vim port

DesktopOS installs [Vim](https://www.vim.org) as `/Desktop/Tools/vim`, from the submodule in
`external/vim`, and as `vi`, `view`, `ex` and `vimdiff`, links to it that choose how it starts. It is
the [Terminal's editor](../../services/terminal.md#opening-files) unless a person chooses another.
Its own files are in `/Desktop/Data/Vim`: syntax highlighting, indenting, color schemes, the plugins
it comes with and the manual, which `:help` opens. A person's are where they are anywhere, `~/.vimrc`
and `~/.vim`.

It has no GUI, interpreters (`:python` and the like), jobs, channels, `:terminal` or client-server.

## What is left out

The system takes no code under the GPL or LGPL, and some of Vim is.
[vim-port.py](../../tools/vim-port.py) lists each file left out beside the reason, and stops the
build if a file it would use says it is under either, as a new version's may. What that costs, and
what this port has in its place:

| Left out | Instead |
|---|---|
| `src/xdiff`, the diff behind `vimdiff` and `diff()`, LGPL | [diff.cpp](diff.cpp). Where several edits are equally short it may show another than upstream's does, and `algorithm:histogram` is the same as `patience` |
| `src/sha256.c`, which descends from GPL code | [sha256.c](sha256.c), for undo files |
| Encryption, `:X` and `'key'`, which uses that hash, and whose ciphers are no longer safe | Nothing. A file Vim encrypted elsewhere cannot be read |
| `src/pty.c`, from the GPL program screen | Nothing: only jobs and the GUI use it |
| Browsing tar archives | Nothing. Compressed files still open, by the tools that decompress them |
| Highlighting of AsciiDoc, initng and poke | Nothing. LACE's is left out too, since its license asks for changes to be sent to its author |
| Word lists for spelling, some of which are LGPL | Vim offers to download the one `:set spell` needs |

Also left out, for size or for want of something they use: `:hardcopy`, menus in other languages,
the list of changes in each version before 9, and upstream's own tools and tests.

The rest of Vim's files say their own terms where they differ from Vim's, MIT's and BSD's among them,
and are installed with those notices in them. The manual is under the Open Publication License and is
installed as upstream has it.

Vim's [license](https://github.com/vim/vim/blob/master/LICENSE) asks that a changed copy says that
it is one and how to reach whoever changed it. `:version` and the screen Vim starts with do, with
this repository's address, where the changes are.

## Commands

Upstream forks to run a command, and nothing forks here. [shell.c](shell.c) takes the place of that
part of `os_unix.c`, with `posix_spawn`. `:!`, filters, `:read !`, `system()` and `systemlist()`, and
the wildcards Vim leaves to the shell work as documented. Text for a filter or from `system()` passes
through a temporary file in `$TMPDIR`, never a pipe, so it is read once the command has ended.
`'shell'` is `$SHELL`, zsh in a session.

**Ctrl-C** reaches only the shell's own job ([interrupts](../../services/terminal.md#interrupts-and-window-changes)),
which is Vim, so Vim passes it to the command it is waiting for, and a change of the window's size
too.

**Ctrl-Z** and `:stop` start a shell within Vim, and leaving that shell returns to Vim, as upstream
does on a system without job control: a program here cannot stop itself, only what started it can.
While a command runs, the terminal is the command's, so Ctrl-Z then stops Vim and not the command,
which goes on.

## The terminal

There is no terminfo, so Vim uses the description of xterm it has built in.
[capabilities.h](capabilities.h) adds to that what the [Terminal](../../services/terminal.md#screen-operations)
has and the description lacks, among it colors, the alternate screen, the mouse, a curly line under a
misspelling, and a cursor that is a bar while inserting and a line while replacing. Vim picks colors
for a dark or a light background by the Terminal's answer about its own. `defaults.vim` asks for the
[mouse](../../services/terminal.md#mouse-reporting), so the wheel scrolls Vim's text and dragging
selects it; hold Shift to select as in any other program, or `:set mouse=`. There is no link to the
clipboard: `"+` and `"*` are ordinary registers, and the Terminal's copy and paste work over Vim as
over any program.

## How it is built

`auto/config.h` is written by hand, in place of the one upstream's configure would, and says why each
feature it leaves off is. Every source is compiled from a copy that vim-port.py makes, unchanged but
for `vim.h`, `feature.h`, `os_unix.c` and `term.c`: Vim's sources include `vim.h` from beside
themselves, and it `xdiff.h`, so only a copied tree finds [the one here](xdiff/xdiff.h). Each change
checks that the text it replaces is there exactly once, so an upstream change fails the build rather
than quietly dropping one of these.

To move to another version, check out its tag in `external/vim`
([submodules](../../README.md)), and build.

## Testing

```sh
tools/run.py test <arch> --headless --tests useNamespace,useVim
```

`useVim` in [testsuite.cpp](../../apps/testsuite/testsuite.cpp) has a script check commands, the
diff, an undo file, highlighting and the manual, and types an edit on a terminal.
