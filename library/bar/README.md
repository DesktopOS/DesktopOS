# Bar items

An item on the desktop bar is an icon with a tooltip, and what pressing it shows: a menu, a
slider, or nothing. The service that owns what an item shows publishes it, or an installed
application does ([items of applications](#items-of-applications)), and the
[Shell](../../apps/shell/README.md#bar-items) draws it at the right of the bar, before the clock. The
Shell knows nothing of batteries or networks; it draws what each item reports and passes on what the
person does with it.

| Item | Published by | Pressing it opens |
|---|---|---|
| `bar.battery` | [Power](../../services/power.md#the-battery-on-the-bar) | nothing; its tooltip describes the battery |
| `bar.brightness` | [Compositor](../../services/windows.md#brightness) | a slider |
| `bar.volume` | [Audio](../../services/audio.md#the-volume-on-the-bar) | a slider, Mute, and the outputs to play through |
| `bar.wireless` | [Wireless](../../drivers/wireless.md#the-bar-item) | a menu of networks, and dialogs to join them |
| `bar.bluetooth` | [BluetoothDevices](../../drivers/bluetooth.md#the-bar-item) | a menu of paired devices, and of devices to pair with |
| `bar.camera` | [Cameras](../../drivers/camera.md#on-the-bar) | a menu of the programs using a camera, while one does |
| `bar.microphone` | [Microphones](../../services/microphones.md#on-the-bar) | the level, Mute, and the microphones to record from, while a program records or they are muted |
| `bar.remotelogin` | [Policy](../../services/policy.md#who-is-logged-in) | a menu of who is logged in from another computer, while anyone is, each with End |
| `bar.crashreporter` | [CrashReporter](../../services/crashreporter.md#on-the-desktop) | a menu of the programs that crashed, and of a GPU that failed |
| `bar.processor`, `bar.memory`, `bar.gpu` | [Meters](../../services/meters.md) | a menu of the figures behind the meter's graph, Open Activity, and Hide from the Bar |

## The protocol

A service serves the [BarItem](baritem.capnp) interface under a service name starting `bar.`,
declared in its manifest's `services` beside its own names. The Shell declares `bar.*`, finds every
such name in the system's manifests (`Catalog::barItems` in
[catalog.h](../../user-include/applications/catalog.h)), opens each once it has started, and follows
its `state`. Opening a name starts its service, if it was not running, as opening any service does.

The Shell is the client and the service the server, so the Shell finds items rather than items
finding the Shell: a service needs no way to reach the desktop. When its connection closes because
the service ended, the Shell opens the name again, which starts it again
([When a service ends](../loader.md#when-a-service-ends)); the item leaves the bar if that open
fails, or if the service ended before it ever answered.

An item's state is what the bar shows of it:

- **The icon**: one of the pictures the bar draws in its own colors (`Picture`), with a value for
  those that show one, a battery's charge or whether Wi-Fi is connected, or with a graph of the
  latest readings beside it (`graphed`, `history`), as a meter draws the processors' use, which the
  bar draws as a [graph icon](../ui/README.md#icons-and-alignment); or a picture of a compiled icon
  set in `/Desktop/Icons`.
- **The name and tooltip**: the name names the icon for accessibility rather than being drawn; the
  tooltip is shown as the bar's own icons' are.
- **What pressing it does**: nothing, as for a reading; `activate` with no entry; open its first
  menu; or open its level's slider.
- **A notice**: a meter and a line of text, which the bar shows under itself for a moment, with the
  item's icon, whenever the item announces. The keys that change a level announce, as do
  headphones' own volume controls, so the bar shows what they did; see
  [Notifications](../../apps/shell/README.md#notifications).
- **A status**: what its program is doing, which marks the icon and starts its tooltip, as a crash
  shows Failed until the menu is opened. A time-critical one interrupts, if the program may, and its
  buttons act as the menu's actions do. See [status.md](../../services/status.md).
- **Whether it is shown**: an item can be absent, as the battery is on a machine without one.

A menu's entries are actions, separators, entries that open another of the item's menus in its
place, and entries whose text the Shell copies to the clipboard or whose URL it opens as `Open.url`
does. The last two call nothing on the item, so an item needs no window or browser of its own to
offer an address to copy or a page to open. An entry can be disabled, carry a check or radio mark,
and have detail text at its right.
Choosing an action calls `activate`, which can answer with a **form**: a dialog the Shell shows for
the item, with notes, text fields and check boxes, or with nothing to submit, a message with only
Close. A text field can be secret, and can require a
length; a field can be disabled while a check box is on. Submitting calls `submit`, and while it is
answered the dialog says what the form's `busy` says; the answer closes the dialog or replaces it,
as with the reason a password was refused.

A **level** is a value set with a vertical slider, with its value and unit above it, check boxes
(**toggles**) below it, as Mute is below the volume, and below those, radio buttons under a heading
(**choices**), one of them selected, as the outputs sound plays through are.

Everything an item shows comes from its state, so a menu stays current while it is open: the Wi-Fi
menu shows a scan's networks as they arrive. The Shell tells an item which of its menus it shows,
as the popup opens and when an entry opens another menu in its place (`opened`), for an item that
refreshes a menu then, as Wi-Fi scans for networks when its menu opens and Bluetooth for devices to
pair with when its pairing menu does.

### What the Shell does for every item

The Shell gives every item the same behavior, so a service only describes its item:

- It draws the icons in the order the `system.panel.items` setting lists their names, and the rest
  after them in order of name.
- Pressing an icon again closes what it opened; pressing another switches to it.
- A level's slider sends one change at a time, and the latest value once the last is answered.
  While its own changes are being sent the Shell shows the slider's value rather than what it hears,
  since those answers are behind it; once sending stops it reads the state again.
- Toggles, a level's choices, menu choices and submissions are sent as they happen, and like the
  slider's, a toggle or choice being sent shows what the person chose rather than what is heard.
- A dialog's text is dropped when it closes, a secret field's included, and a secret field's value
  is cleared from the Shell's copy once sent.

## Publishing an item

[`<bar/publisher.h>`](../../user-include/bar/publisher.h) is a service's side. The service
describes its item with the plain values of [`<bar/item.h>`](../../user-include/bar/item.h), which
need no encoding and so can be tested on the build machine, hands each `Provider.connect` for its
`bar.` name to a `Publisher`, and calls `publish` whenever what it shows changes; the publisher
answers the watching Shell only when the state differs. It implements `bar::Actions` for what the
item does when it is used. The publisher refuses calls the current state does not offer, a disabled
entry or a level the item does not have, before they reach the service. `announce` asks for the
notice, and `watched` says whether a Shell is connected to see it.

A status goes in `State::status`. The publisher stops showing a New or Failed one once a person has
opened the item, and a time-critical one they dismissed, which it tells `dismissed`. The same status
published again stays hidden; publish a different one, or none, before it to show it again.

libbar.so carries the schema's code, so a program naming `bar` in `program_libraries` links no
second copy.

## Items of applications

An installed application provides no services, so it puts an item on the bar by handing the
compositor the end of a channel it serves BarItem on, with `Compositor.addBarItem`, which needs
`windows:bar` ([items on the bar](../../services/windows.md#items-on-the-bar)). A bundle has the
scope as declared, with nothing on its [review sheet](../../services/policy.md#the-review-sheet),
as Windows, macOS and Linux ask nothing before a program shows an icon in the tray or menu bar; full
access has it too. The program passes its own end to a `Publisher`'s `connect`, as a service does
each connection, and keeps it open for as long as the item should be on the bar. The item leaves the
bar if the desktop's end closes, as when the Shell restarts, which `connect`'s `ended` reports, so
the program puts it there again with a new channel. To take it off the bar earlier, the program
calls the publisher's `disconnect`.

An application that keeps [launch entries](../../services/open.md#kept-entries) of its own names in
`addBarItem` the one an item is for, as [Linux's programs'](../../services/vms/bridge.md#tray-icons)
are. The item then has the entry's name and icon, and is hidden by itself.

The Shell takes each item with `Compositor.nextBarItem`, which names the application that put it
there, and follows it as it does a service's, until the channel closes and the item leaves the
bar. The Shell shows it so that it cannot pass for the system's
([items.h](../../apps/shell/items.h)):

- Its picture is the one it draws and sends as `icon.pixels`, at most `bar::kMaximumPicture` pixels a
  side, or the one `icon.name` names in its bundle's own icon set
  ([bundle icons](../sdk.md#bundle-icons)), or with neither, the application's icon; never one of
  the bar's own pictures, a value or a meter.
- Each of its menus starts with the application's name, as the application catalog gives it
  ([application entries](../../apps/shell/launcher.md#application-entries)), and
  the first ends with **Hide from the Bar**, which adds the application to `system.panel.hidden`
  ([Bar items](../../apps/shell/README.md#bar-items)). Its own entries whose identifiers start with
  `#shell:` are dropped, since the Shell's are named so.
- Its status is shown with its name. A time-critical one interrupts only if the program was given
  [`windows:interrupt`](../../services/status.md#who-may-interrupt).
- A dialog it answers with is not shown, so it cannot ask for a password on the bar, and it shows
  no notice. It can open a window of its own instead: before the Shell sends it an action a person
  chose, it lets the program bring one window forward
  ([activation](../../services/windows.md#activation)), so a file dialog opened for an entry has the
  focus.

The suite's `useApplicationItems` checks that the compositor hands the suite's item over as the
suite's and that it reads as published, its picture and its copy and link entries included, and that its statuses end
as they are seen and dismissed, and `useDeclaredUse`
that a program without the scope is refused.

## Limitations

- A `bar.` name is the system's: the manifest parser refuses a bundle's use of one, since an item
  can act with its service's authority.
- An application's item cannot show a dialog or a notice.
- An item hidden from the bar comes back only once it is taken out of `system.panel.hidden`, on
  the Panel page of Settings or with the `Settings` command.
- Pressing is the only interaction. There is no secondary press, drag or scrolling on an item.
- An item has one icon. A service with two things to show serves two names.
- Each item's state is shared by all its connections, so it assumes one desktop, as the Shell is.
