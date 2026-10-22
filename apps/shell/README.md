# Desktop shell

Production boots `Shell` with the environment configured in the root Meson file.
The top bar is one row: a button for each workspace, the launcher's icon, Quick Launch and the
current window on the left, then a spacer, then the battery if there is one, the brightness icon if the display has a
backlight the system sets, the volume icon once Audio answers, the Wi-Fi icon when a radio is
present, and a local-time clock at the far right, written as the
[region settings](../../library/locale.md#the-region-settings) have it. A one-unit rule sets the workspaces apart from the
launcher, and Quick Launch from the current window. The controls the UI library has no control for,
the workspace and application buttons and the rules, are the shell's own ([bar.h](bar.h)).
It is dark and translucent, drawn with the HUD palette (`ui::hudColors`) as the launcher and
notifications are, and so are the menus, sliders and tooltips it opens; the Rename and Wi-Fi
dialogs keep the classic palette, since the compositor frames them as windows. See
[HUD surfaces](../../library/ui/style.md#hud-surfaces).
Nothing is positioned manually, which gives the icons hit testing; a row divides
leftover width among zero-width children, and the spacer is the only one.

Clicking a menu or slider's bar button again dismisses its popup. Clicking a different
popup button switches to that popup. This uses the shared
[popup trigger input handling](../../library/ui/README.md#interaction).

## Launcher

The launcher's icon, or Super+Space, opens the [launcher](launcher.md): the installed
applications, the workspaces, the settings domains, the power actions and a Run row for any other
program, searched as they are typed.
It is a [launcher](../../library/ui/launcher.md) of the UI library's, as each application's menu is.

The shell starts nothing itself: the [Open service](../../services/open.md) opens what the
launcher asks for as itself (see [Opening programs](launcher.md#opening-programs)), and a program
that declares no use of `windows`, such as `zsh` or `top`, runs in a new Terminal window
(see [Terminal launches](#terminal-launches)), and anything else starts by itself. Launch failures
appear on the bar at the start of the spacer, when they fit there. The clock wakes at minute boundaries, or every second
while its tooltip is targeted, and is an element of the bar. Closing applications leaves the bar
available for another launch.

What the shell opens starts with the initial environment, the one the shell itself starts with, not
the shell's own. Production sets PATH, HOME, TMPDIR, TERM, COLORTERM, LC_CTYPE and PWD, and leaves
LANG unset so programs follow the [region settings](../../library/locale.md#the-c-library). Shell does not
run zsh startup scripts; `.zshrc` customization applies when zsh starts.

## Power

The [Power service](../../services/power.md) does the work; the shell only
requests and displays, and makes no shutdown decisions itself.

Sleep, Shut Down and Restart are the launcher's Power menu. Sleep suspends the machine and returns
once it wakes; a machine that cannot suspend leaves "This machine cannot sleep" in the status line,
and the log says which device kept it awake; one that wakes with a device its driver could not
bring back leaves "A device did not wake", and the log names it.

Menus use the [shared menu controls](../../library/ui/README.md#interaction): hover selects a row;
Up/Down wrap through enabled rows, Home/End select the ends, Enter/Space activate, and Escape
or Tab dismiss. The selected workspace has a radio mark in the gutter. Menus scroll if the
output constrains their height.

The machine's power button suspends it without involving the shell; see
[the buttons](../../services/power.md#the-buttons).

The battery is shown only when present, with its percentage in the middle. While
it charges, a bolt takes the percentage's place. On mains power without charging,
a plug takes its place regardless of charge level. A battery whose last full charge
the firmware does not report is drawn without a fill or percentage; the bolt or plug
can still show its power state.

Hovering over the battery, volume, brightness, Wi-Fi or clock for half a second opens a
[tooltip](../../library/ui/README.md#tooltips) without taking keyboard focus or intercepting
pointer input. Volume and brightness show their current percentages. The clock shows the full
local date, time with seconds and time zone in the same conventions. The clock is as wide as the
widest hour it can show, measured again when the settings change. The battery tooltip describes the
first installed battery: charge and power state, AC adapter status, reported model/serial,
remaining/full/design capacities, full capacity as a percentage of design, rate, estimated time
to full or remaining while charging/discharging, and voltage. Missing firmware readings are
omitted or marked unknown; current-based rates stay in mA when voltage is unavailable.
Service updates refresh visible tooltips. Leaving, clicking, scrolling or typing dismisses
them, and opening a menu, slider or dialog suppresses them.

## Workspaces

The bar starts with a button for each [workspace](../../services/windows.md#workspaces), in order,
once the compositor has answered `Compositor.workspaces`, which the shell follows so the buttons
change with Super shortcuts too. Each is as wide as its name, up to 160 units, which longer names
are cut short to with an ellipsis. The one shown stands on the field color with the selection color
along its bottom, as a tab does, and a workspace holding no windows has its name in the secondary
color. Its tooltip gives its name, how many windows it holds, and for the first nine, the Super key
that shows it.

Pressing a workspace's button shows it. Pressing the shown one's opens a menu below it: Rename…,
Delete Workspace, which is disabled while there is only one, Reset Arrangement, a separator, and New
Workspace. A secondary press on any workspace's button opens the same menu at the pointer, acting on
that workspace. Delete Workspace deletes it, its windows joining the workspace before it; Reset
Arrangement forgets where applications' windows go back to in it
([windows.md](../../services/windows.md#where-windows-go-back-to)); and New Workspace makes one
with a default name and shows it. The menu below the button is an
[anchored popup](../../services/windows.md#anchored-popups) and closes when it loses focus.

Rename… opens a dialog of the panel with the workspace's name in a field that has focus,
and Rename, the default button, so Enter renames; it is disabled while the field is empty.
Cancel and the close button leave the name alone. The shell asks the compositor for each
change and shows what `Compositor.workspaces` then reports, so a refusal leaves the bar as it
was, with a message beside the field.

## Quick Launch

After the launcher's icon are the icons of the programs pinned to Quick Launch, in order: each
program's own icon, or the generic one, with its launcher entry's name as its tooltip. Pressing one
opens the program as its launcher row does. A secondary press on one offers Move Left, Move Right
and Unpin from Quick Launch, and one on the [current window](#current-window) offers Pin to Quick
Launch, or Unpin when it is there; a program with no launcher entry cannot be pinned.

The programs are the `system.panel.quickLaunch` setting ([panel.json](panel.json)), each named as
the Loader names it: Terminal and Files unless changed. The shell saves each change to it and
follows it, so a change saved by the Settings window or the `Settings` command reaches the bar too.
A program the setting names that has no launcher entry, as a bundle that has been removed, is left
off the bar and kept in the setting.

## Current window

After the launcher's icon, the bar shows the
[current window](../../services/windows.md#the-current-window) once the compositor reports one:
its program's own icon, or the generic one, and its title, as wide as they are, up to 320 units or
a quarter of the bar, which a longer title is cut short to. The shell follows `Compositor.current`,
so it changes as focus moves and as the window's title does, and finds the icon in the program's
launcher entries, as the window's frame does. Pressing it asks the window for its menu with
`Compositor.currentMenu`, which hangs below the button rather than below the window's caption icon;
pressing it again while the menu is open closes it, as Super+M does. A window with no menu ignores
the request.

## Brightness

The brightness icon, a sun, is on the bar only when the compositor answers
`Compositor.brightness`, which it does for a display with a backlight; only the AMD
driver's panel has one. Pressing it opens an anchored popup centered below it: the brightness
as a percentage over a vertical slider from 0 to 100. The slider has focus as it opens,
so the arrow keys move it a step and Page Up and Down move it ten, the step the
brightness keys take; the pointer drags it or moves it to a press beside the thumb, and
the wheel moves it a step. It closes when it loses focus.

The compositor owns the brightness
([Brightness](../../services/windows.md#brightness)). Each move of the slider is sent
with `Compositor.setBrightness`, which shows it at once and saves it. The shell follows
`Compositor.brightness`, so a brightness key or the Settings app moves the slider as
soon as the compositor applies the change. While its own moves are still being sent the
shell ignores what it hears, since those answers are behind the slider; a change the
compositor makes after the last move is answered after that move's reply, so it still
reaches the slider.

## Notifications

A brightness, volume or mute key shows the level it left in a passive
[HUD surface](../../services/windows.md#hud-surfaces) at the right under the bar: the key's
picture, a meter and the percentage, in the HUD's colors ([notice.h](notice.h)). Muted output
shows a crossed-out speaker, an empty meter and "Muted". It stays for
1.5 seconds after the last such key, and a key held down keeps it up, following the level as the
service reports it. The compositor sends the keys to the panel as
[panel events](../../services/windows.md#panel-events) once it has applied them, so a slider or
Settings changing the level shows nothing. A brightness key on a display without a backlight the
system sets, or a volume key before Audio answers, shows nothing either. Nothing tests this
automatically; it was checked on the screen under QEMU with the volume keys.

## Volume

The speaker icon opens a volume overlay with the same percentage, slider, focus,
and input behavior as brightness, and a Mute check box below the slider. It
appears once the audio service answers, including on machines without an output
device. While output is muted the icon is a crossed-out speaker and the slider
keeps the level unmuting restores. The shell sends each move through
`Audio.setMasterVolume`, which unmutes, and each click of Mute through
`Audio.setMasterMuted`, and follows `Audio.masterVolume` so changes through
Settings and the keys reach the overlay. Pointer moves and clicks are coalesced
while a request is in flight; an immediate read after sending reconciles the
overlay with the service.

The [audio service](../../services/audio.md#master-volume) owns master volume and
mute, applies them to all streams, and saves `system.audio.volume` and
`system.audio.muted` after the changes settle.

`Shell --smoke` opens the panel, paints the bar, opens the launcher with "s" typed in it,
paints it, and exits. The test suite runs it: the bar's layout, the workspace and current window
buttons and the icon's hit testing are checked on the build machine, the launcher's model by `shell launcher`, and the HUD surface
protocol by the suite's `useHud`, and this covers them together.

## Wi-Fi

The shell uses [WirelessNetworks](../../services/wireless/wirelessnetworks.capnp)
from the [wireless service](../../drivers/wireless.md#the-wireless-service). The service
owns radio policy and saved credentials. The icon is gray while disconnected, has
dots while connecting, and a slash while Wi-Fi or the hardware kill switch is off.
Its tooltip names the connection or failure and, while connected, the signal in
dBm, channel and link rate. Signal and rate are snapshots: status changes refresh
them, and opening the picker asks for a fresh reading. This indicates the radio's
association; the network service can still prefer a wired route.

Pressing the icon opens a scrolling menu below it and scans. The service lists
networks by strongest signal; each row shows its security and signal, marks the
connected network, and identifies saved networks. While connected, a scan reads
what the radio has heard without leaving the network. WPA3-only, WEP and 802.1X
networks are shown but disabled, as are unnamed hidden networks. If several radios
are present, the menu selects one; it initially selects the first managed radio.
Radios left to other programs and radios held off by a hardware switch show their
status and disable scanning and joining.

Choosing an open network connects immediately. Choosing a new WPA2 network opens
a connection dialog with a masked password field. Connect, the default button,
is enabled for 8–63 bytes or a 64-digit hexadecimal key. Other Network… opens a
dialog with a name, an Open network option, and a Hidden network option selected
initially. Manually entered names are limited to 32 printable ASCII bytes by the
field; scanned and saved SSIDs preserve their original bytes and escape non-ASCII
bytes for display. Password fields accept paste and disable copy and cut. Closing
the dialog clears its draft password and editing history. Closing after submission
leaves the service's join request running. A failed join displays the service's
failure and permits another password; the service remembers successful joins only.

Saved Networks… lists remembered networks, including ones outside the current
scan, with Connect and Forget actions. Connect uses `WirelessNetworks.joinKnown`,
so the shell reads no stored key and preserves the service's hidden-network flag.
Forget removes the entry and leaves it on radios using it. Disconnect leaves the
selected radio and pauses automatic joining until another connection request or
service restart. Turn Wi-Fi Off/On applies to every managed radio and is saved by
the service; the laptop's wireless key reaches the same state and updates the shell.

`Shell --smoke-wireless` waits for a radio, paints the picker after scanning, opens
the Other Network dialog, paints it and exits with the service watch outstanding.
The test suite runs it with the simulated radio. Host control tests cover the
picker's enabled states, connection validation and masked text geometry; the window
tests check password clipboard behavior. See [wireless testing](../../drivers/wireless.md#testing-under-qemu)
for service and radio coverage.

## Terminal launches

`Terminal` opens a new terminal with zsh running in it. From an existing command
shell, `Terminal [--hold] [program [arguments...]]` can run another terminal program
instead. Each instance runs one program and owns its screen and a
[pseudoterminal](../../services/terminal.md#pseudoterminals), whose slave end it gives its child
as all three standard streams. It preserves arguments and environment, and waits for that child.
Child exit closes the window and supplies Terminal's exit status. With `--hold`, the window stays
open after the child exits, showing its status, until it is closed; keys then only move the view.
Closing the window terminates the immediate child and closes the master end, a hangup for
everything still holding the slave end; there is no process-group or recursive descendant
termination facility.

Only that child and the programs it passes the slave end on to write to the window.
A program started with no streams has no terminal (see
[standard streams](../../services/output.md#standard-streams)), so the Loader
starts a command-line program launched from the bar as `Terminal --hold program`, in
a window of its own rather than one already open. See
[terminal behavior](../../services/terminal.md) for stream and foreground contracts.

## Compositor integration

`createWindow(role=panel)` claims one undecorated desktop panel. The compositor
reserves 29 logical units above tiled applications: the bar's 22-unit controls with 3 above
and below, and the one-unit rule the shell draws along its bottom edge. Closing the panel releases the
reservation. The first client may claim the role; restricting it to a desktop
capability is future access-control work.

The panel uses the same frame leases and Skia drawing boundary as other clients.
Its geometry does not require CPU pixel mappings in the compositor protocol.
