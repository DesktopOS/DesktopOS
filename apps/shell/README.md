# Desktop shell

Production boots `Shell` with the environment configured in the root Meson file.
The top bar is one row: an app-name field and a Launch button on the left, then a
spacer, then a local-time clock, the battery if there is one, and the power icon
against the right edge. Nothing in it is placed by hand any more, which is what
gives the icons hit testing; a row shares what is left over among the children
whose width is zero, and the spacer is the only one.

Type an installed name such as `Settings` or `Console`, then press Enter or click
Launch. Submitting clears the field. Names are case-sensitive; bare names resolve
under `/Desktop/Apps`, and absolute executable paths also work. The field contains
one program name, not a command line with arguments or shell expansion. Empty
input does nothing, and launch failures appear beside the field.

The shell launches every name directly through Loader without classifying apps.
It uses the native UI field's editing and focus behavior, including its current
64-byte input limit. The clock wakes at minute boundaries and is an element of the
bar rather than text drawn beside it. Closing applications leaves the bar
available for another launch.

The shell sends its inherited environment unchanged to Loader, including custom
variables. Production sets PATH, HOME, TMPDIR, PWD, TERM and COLORTERM. Shell does
not run zsh startup scripts; `.zshrc` customization applies when zsh starts. The
shell does not change its working directory, so its inherited PWD remains correct.
A future file-manager launch action that changes directory must also replace PWD:
working directories are currently library state initialized from the environment.

## Power

Everything here is the [Power service's](../../services/power.md); the shell asks
and draws, and decides nothing about stopping the machine itself.

The power icon opens a menu offering Shut Down and Restart. The menu is an
[overlay](../../services/windows.md#window-roles) anchored under the icon, and it
closes when it loses the focus -- which a press anywhere else gives it.

The machine's own power button raises the same two choices in a centred overlay
with a Cancel beside them. A press of that button is a question rather than an
instruction: somebody may have leant on it, and a machine that stopped because of
that is a machine that lost whatever was open.

The battery is drawn only when there is one. Neither machine this builds for has
one, so what the desktop shows here is nothing, and that absence is what the tests
assert. A battery whose last full charge the firmware will not report is drawn as
an empty outline rather than as a flat battery -- those are different machines.

`Shell --smoke` opens the panel, paints the bar, opens the power menu as though
the icon had been pressed, paints that, and exits. It is what the test suite runs:
the bar's layout and the icon's hit testing are checked on the build machine and
the overlay protocol by the window tests, and this is the two joined up.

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

`createWindow(role=panel)` claims one undecorated desktop panel. The compositor
reserves 36 logical units above tiled applications. Closing the panel releases the
reservation. The first client may claim the role; restricting it to a desktop
capability is future access-control work.

The panel uses the same frame leases and Skia drawing boundary as other clients.
Its geometry does not require CPU pixel mappings in the compositor protocol.
