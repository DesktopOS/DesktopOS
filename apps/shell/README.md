# Desktop shell

Production boots `Shell` with the environment configured in the root Meson file.
The top bar contains an app-name field on the left and a local-time clock showing
hours and minutes on the right. Type an installed name such as `Settings` or
`Console`, then press Enter or click Launch. Submitting clears the field. Names are case-sensitive; bare names resolve under
`/Desktop/Apps`, and absolute executable paths also work. The field contains one
program name, not a command line with arguments or shell expansion. Empty input
does nothing, and launch failures appear beside the field.

The shell launches every name directly through Loader without classifying apps.
It uses the native UI field's editing and focus behavior, including its current
64-byte input limit. The clock wakes at minute boundaries. Closing applications
leaves the bar available for another launch.

The shell sends its inherited environment unchanged to Loader, including custom
variables. Production sets PATH, HOME, TMPDIR, PWD, TERM and COLORTERM. Shell does
not run zsh startup scripts; `.zshrc` customization applies when zsh starts. The
shell does not change its working directory, so its inherited PWD remains correct.
A future file-manager launch action that changes directory must also replace PWD:
working directories are currently library state initialized from the environment.

## Console launches

`Console` opens a new terminal with zsh running in it. From an existing command
shell, `Console [program [arguments...]]` can run another console program instead.
Each instance owns its screen, input discipline and stream servers. It sends three
separate Stream connections to its child, preserves arguments and environment,
and waits for that child. Child exit closes the window and supplies Console's exit
status. Closing the window terminates the immediate child and closes its streams;
there is no process-group or recursive descendant termination facility.

The service named `console` remains a fallback for programs started without streams.
Explicit Console launches do not use that shared terminal. See
[terminal behavior](../../services/terminal.md) for stream and foreground contracts.

## Compositor integration

`createWindow(panel=true)` claims one undecorated desktop panel. The compositor
reserves 36 logical units above tiled applications. Closing the panel releases the
reservation. The first client may claim the role; restricting it to a desktop
capability is future access-control work.

The panel uses the same frame leases and Skia drawing boundary as other clients.
Its geometry does not require CPU pixel mappings in the compositor protocol.
