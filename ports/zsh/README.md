# Minimal zsh port

DesktopOS builds the zsh 5.9 core as `/Desktop/Apps/zsh`. The generated headers and module
metadata come from `tools/zsh-port.py`, so the target build does not need Autoconf or a runnable
target-side build tool.

The port intentionally targets a small, useful shell. It supports shell syntax, variables,
builtins, functions, `cd`, pathname expansion, sourced scripts, and foreground external commands
with arguments, environment variables, standard handles, and exit status propagation. Basic
interactive input works through the console without zsh's line-editor module.

Pipelines, redirections, background processes, subshells, job control, signal handling, loadable
modules, completion, and persistent history are outside this initial port. Attempts to use process
constructs that require `fork()` fail with a shell diagnostic instead of invoking an incomplete
compatibility path.
