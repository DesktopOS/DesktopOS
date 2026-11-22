# Bar items

An item on the desktop bar is an icon with a tooltip, and what pressing it shows: a menu, a
slider, or nothing. The service that owns what an item shows publishes it, and the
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
| `bar.crashreporter` | [CrashReporter](../../services/crashreporter.md#on-the-desktop) | a menu of the programs that crashed |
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
  item's icon, whenever the item announces. The keys that change a level announce, so the bar shows
  what they did; see [Notifications](../../apps/shell/README.md#notifications). A notice can have
  actions instead of the meter, buttons that act as its menu's actions do, as a crash's notice
  offers Details and Restart.
- **Whether it is shown**: an item can be absent, as the battery is on a machine without one.

A menu's entries are actions, separators, or entries that open another of the item's menus in its
place. An entry can be disabled, carry a check or radio mark, and have detail text at its right.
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

libbar.so carries the schema's code, so a program naming `bar` in `program_libraries` links no
second copy.

## Limitations

- Only system services can publish items: a bundle can provide no service, and the manifest parser
  refuses a bundle's use of a `bar.` name, since an item can act with its service's authority.
- Pressing is the only interaction. There is no secondary press, drag or scrolling on an item.
- An item has one icon. A service with two things to show serves two names.
- Each item's state is shared by all its connections, so it assumes one desktop, as the Shell is.
