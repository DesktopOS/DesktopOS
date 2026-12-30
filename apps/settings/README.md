# Settings

Run `Settings` from the launcher or a shell. Its window opens
[floating](../../services/windows.md#floating-windows) in the middle of the screen, 760 by 620
units, or as much of that as fits.

One Settings window runs at a time: Settings declares a
[single instance](../../services/open.md#single-instances). Opening it again, from the launcher, by
a `settings:` URL or by `Settings` run in a shell, shows the domain asked for in the window already
open and brings that window forward ([activation](../../services/windows.md#activation)); the copy a
shell started hands it what it was asked and ends at once. `Settings --smoke` opens a window of its
own.

The window is generated from the installed schemas. [The form](../../user-include/ui/settings/form.h) walks
every system domain -- each `system.*` schema in `/Desktop/Settings/System` --
and builds one control per leaf key using the
[native controls](../../library/ui/README.md). A [list](../../library/ui/README.md#list-boxes) down
the window's left side names each domain, and the window shows the settings of the one selected
there beside it; choosing another shows its settings instead. It also names the
[About](#about), [Privacy](#privacy), [Encryption](#encryption), [Display](#display),
[Mouse](#mouse), [Launcher](#launcher), [Remote Login](#remote-login), [VPN](#vpn), [Media
Extensions](#media-extensions) and [Default Apps](#default-apps) pages, of which Display, Mouse, Launcher, Media Extensions and Default
Apps stand in for domains that are then not listed.
Applications' domains are not shown: an
application presents its own settings in a window of its own, though the
command line below reaches them. The schema chooses each control:

| Schema | Control |
|---|---|
| anything under `"readOnly": true` | a label showing the value, an enum's by its title |
| `"type": "boolean"` | checkbox |
| a property with `enum` | a column of radio buttons bound to the selected value, captioned by the parallel `x-ui-enum-titles` where the schema gives them |
| a property with `enum` and `"x-ui-control": "dropdown"` | a drop-down of the same captions, for a list too long for radio buttons |
| a number with `"x-ui-control": "dropdown"` and `x-ui-presets` | a drop-down of those values, captioned by the parallel `x-ui-enum-titles`, for a range people choose a few round values from; the presets do not constrain the value, and one between them is shown as it is spelled, with its unit |
| `"type": "string", "format": "color"` | a color picker with a swatch and hex field |
| a bounded number or integer with `"x-ui-control": "slider"` | a horizontal slider with a readout of its value and unit |
| a bounded number or integer with `"x-ui-control": "spin"` | a [spin box](../../library/ui/README.md#spin-boxes) stepping by `x-ui-step`, with its unit beside it, for an exact value from a small range |
| `"type": "object"` | a heading, and the properties below it |
| an object with only `additionalProperties`, a map | a heading, a drop-down of its entries with Remove, a name field with Add, and the chosen entry's settings, or its one control if the entries are single values; see [Maps](#maps) |
| an array of objects with `x-ui-entry-title` | the same, each element named by that member; see [Maps](#maps) |
| a string with `"x-ui-keys-of": "<map>"` | a drop-down of that map's entries, the map's key relative to the domain |
| a string with `"x-ui-control": "font"` | a drop-down of the installed font families, or with `"x-ui-font": "fixed"` of those with fixed-pitch faces |
| a string with `"x-ui-control": "application"` | a drop-down of the installed applications that open files or URLs, by the names people see |
| a string with `"x-ui-control": "zone"` | a time zone: a drop-down of regions, UTC first, and one of the chosen region's places from the database's `zone1970.tab`; see [time zones](../../services/time.md#the-systems-zone) |
| a string with `"x-ui-control": "file"` | a path: a text field with Browse, which opens an [open dialog](../../library/ui/files.md#dialogs) offering the kinds of file `x-ui-file-types` lists, each a `name` and its `extensions`; the path chosen fills the field |
| a fixed-length array | a bounded scroll of one control per element |
| an array of single values of any length | a list of its items with Move up, Move down and Remove, and a field with Add; items are written in the order shown |
| anything else | a text field |

Besides those, `"x-ui-enabled-when": {"key": "<sibling>", "value": <value>}` disables a setting and
its caption while the sibling key has another value, such as a static address while addressing is
automatic. `"x-ui-hidden": true` shows no control for a key the form still loads and writes, and
`x-ui-entry-noun` names a map's entries in its controls. A control's tooltip is the schema's
`description`, with a spin box's limits after it.

The list of pages runs down the window's left side, above a [status bar](../../library/ui/README.md#status-bars)
along its bottom edge. Settings scroll in the space beside the list, above an etched line and
Restore defaults. They fill the space as the window is resized, the bar at its right edge. Object
and array headings use bold text and extra space around their rows. The viewport
grows with the window; arrays retain their own bounded scrolling inside it. Each page keeps its
scroll position while another is shown.

A page is made of sections: each group and map at its domain's top level, and each run of settings
between them. They [flow](../../library/ui/README.md#flows) down the viewport in one column while
they fit it, and when they would scroll in a window wide enough for two columns of at least 440
units (`Form::kColumn`), they are laid side by side in as few columns as fit them, in order, such as
Appearance's color schemes beside its wallpaper and fonts. A section stays whole, so a page that is
one long section scrolls in one column. Every column's captions share the form's one column width.
Text fields that can hold long values, such as paths, grow with the column; a slider and the field
naming a map's new entry stop at 320 units (`Form::kControl`), and drop-downs, spin boxes and
buttons keep their own widths. The other pages flow the same way, each section at most 640 units
wide so that a button stays near the line it acts on: the [Privacy](#privacy) page's table and the
application selected in it side by side in a window wide enough, for instance.

Each setting has its label, then its control; radio choices form a column whose
caption aligns with the first option. The labels share one column on every page, as wide as the
widest of all of them, so each page's controls start in the same place. A check box sits in the
control column with its title after it, and its box, like a radio button's, is 2 units further in,
where a field's white, a drop-down's and a slider's channel start inside their edges. A text field's
label is the schema's `title` followed by
any `minimum`, `maximum` and `x-ui-unit` it declares, so the range is visible before
it is enforced; a slider, spin box or drop-down of presets shows those itself and is labeled by the
title alone. Adding a property to a schema adds a setting to this window; `form.h` names none.

Slider and spin box annotations require numeric `minimum` and `maximum` with a nonempty range
the toolkit's float binding can represent. `x-ui-step` supplies a positive step,
one by default; Page Up/Down moves ten steps, capped at the range. Integer sliders and spin boxes
require integer bounds and steps, with bounds within ±16777216. Incomplete or
unsupported annotations use a text field. Enum and read-only declarations take
precedence. These annotations select the UI; they do not constrain values written
through the settings registry.

Mouse and touchpad pointer speeds and touchpad tap sensitivity use steps of
0.05; display brightness, audio volume and the HUD opacities use steps of one percent. Dragging and the arrow keys
move the slider and its readout, and the wheel scrolls the form past a slider without moving it; the
value is saved once the slider stops moving ([saving](#saving)). Values loaded between steps retain their exact stored spelling
until the slider is moved. Number gestures write seven significant decimal digits,
with exact schema bounds at the endpoints. Defaults, domain switching and changes
made elsewhere follow the same rules as the other controls. See the toolkit's
[slider interaction](../../library/ui/README.md#sliders).

The window shows every installed domain a page does not stand in for, such as `system.power`,
`system.files` and the `system.appearance` color schemes, fonts and wallpaper, whose image Browse chooses
from PNG, JPEG, GIF, WebP, AVIF and BMP files, and can change them; the
`system.boot` and `system.log` domains are read-only and shown as labels. Settings draws itself in the saved appearance and redraws when it changes,
reading the domain through its registry rather than opening it a second time. Schema
shapes no installed schema uses yet are covered by
[the host test](controls_test.cpp) with its own fixtures.

The list names the `system` domains and the pages, alphabetically by the title each shows, and the window opens on the first, or on the one `--domain` names, as in
`Settings --domain system.display`, or a `settings:system.display`
[intent](../../services/open.md#intents) does, which is how the [launcher](../shell/launcher.md)'s
Settings menu opens it. A form over one domain, as an application's
settings window is, has no list. Values are loaded from the installed domains and saved under
`/User/Settings`, as each edit is made ([saving](#saving)).

The settings data model, schema validator, JSON adapter, domain layout and
layered store are documented in
[library/settings.md](../../library/settings.md). The command-line interface uses
the same domains, with fully-qualified keys: `Settings get system.display.scale`,
and likewise `Settings set`, `Settings propose`, `Settings reset`, `Settings remove`,
`Settings describe` and `Settings list`.

Use Tab/Shift+Tab to move focus, Space to toggle a checkbox or select a radio, and
arrows to select within a radio group. Each group has one Tab stop. Enter or Space
activates a push button. See
[choice controls](../../library/ui/README.md#checkboxes-and-radio-groups). Enter in a text field
finishes its edit. Appearance colors use the
[native color picker](../../library/ui/README.md#color-picking), and Restore defaults resets its
bound value. Text fields use the [native editing contract](../../library/ui/README.md#text-editing).
Wheel and Page Up/Page Down scroll the list; Up/Down scroll when focus is outside
a radio group, combo box, list, spin box or open color panel; in the list of pages they choose a
page. Tab also brings focused controls into the settings
viewport. In a short window the settings
body scrolls while the list, Restore defaults and the status bar stay visible, provided the window has
room for their fixed heights. The scroll bar's arrows, channel and thumb work with the pointer.
Labels clip rather than wrap, including the status in narrow windows.

## Saving

Each edit is saved once it is complete, as its control says
([`Form::Saving`](../../user-include/ui/settings/form.h)):

- A check box, a radio button, a drop-down, a list's Add, Remove and Move, a map's Add and Remove,
  and a path chosen with Browse are saved at once.
- A slider, a spin box's arrows and the color picker's panel are saved half a second after they stop
  moving, so dragging writes the value once rather than at every step.
- What is typed, in a text field, a spin box or a color's hex field, is saved once the edit is
  finished: focus leaves the field for another control, the window loses focus, or Enter is pressed
  in it ([`FieldOptions::finished`](../../library/ui/README.md#text-editing)). A save another
  control asks for meanwhile leaves the field being typed in alone.
- Restore defaults puts the shown domain's controls back to what its schema declares and saves
  them, once its question below the settings is answered with Restore, since it also takes away
  what a person added to a map, such as a color scheme.
- Closing the window saves whatever has not been yet, as finished.

A save writes only the controls that were edited in the window, every domain's, not only the shown
one's, reading each domain's files again first. Each domain's edits are validated against its JSON
Schema together and its user file replaced atomically; where the schema refuses them together they
are set one at a time, so one it refuses does not keep the rest from being saved. An array is
written whole when any element was edited. An edit that is refused, such as a host name with a
space in it, stays in its control to be corrected, and the status bar names it, as in `Could not
save system.network.hostname: ...`.

An edit finished empty is not saved unless the field is a plain string the schema lets be empty (no
`format`, and no `minLength` above zero), such as a path left unset, or its key is optional, with
no `default`: emptying that resets it, so it is unset again, as a scheme's color made from its
accent is, or takes the value the layers below the user's give it; Restore defaults empties one.
While a field waits for a value, the status bar names it, by domain, then any map entry, then
setting, as in `System / Network / Host name needs a value.`, so one on a page not shown can be found.
A map entry of a single value, such as an application chosen for a type, waits for that value
before it is written. Closing while a save waits cancels the wait, writes what it would have, and
drains outstanding window work.

## Maps

A map is a collection a person adds to, such as the Terminal's color schemes: an
object whose members its schema does not name, only their shape. The form lists
its entries in a drop-down and shows the chosen entry's settings below. Where a setting names one
of its entries (`x-ui-keys-of`), as `system.appearance.scheme` names the color scheme drawn in, the
drop-down starts on that entry and moves to the one the setting names next, whether it is chosen
here or elsewhere; an entry picked from the drop-down to look at stays shown until then. Add makes
an entry of the name typed beside it, as Enter there does, with its settings at the entry schema's
defaults, or a single value to give before it is saved; a name already in the map, or none, is
refused with the reason in the status bar. A map whose keys are applications
(`"x-ui-entry-names": "applications"`) lists them by the names people know, and has no Add, since
programs add to it. Remove takes the chosen entry out, whether a person
added it or the schema ships it. Each is saved at once: an added entry as an empty object with any
settings edited since, and a removed shipped entry as the `null` that removes it (see
[library/settings.md](../../library/settings.md#persistence-and-precedence)). Restore defaults
shows the schema's entries again with their shipped settings, dropping the others, and puts each
shipped entry back with `reset`.

An array of objects shows the same way, each element named by the member `x-ui-entry-title` gives
(which has no control of its own, and which Add sets from the name typed), such as a known Wi-Fi
network by its name. Saving writes the array whole, each element with what was edited of it, so
members the form has no control for are kept.

A map being edited keeps its entries when its domain changes elsewhere, with its
controls refreshed as any others are; one nobody is editing is read again whole,
so an entry another program adds appears. A map inside a map's entry is not
edited in the window.

## Display

The Display page stands in for the `system.display` domain, which the list does not name, so
`Settings --domain system.display` and a `settings:system.display` intent open on it, as do
`Settings --domain displays` and `settings:displays`. It shows the displays the compositor composes
onto, as `Compositor.outputs` reports them ([displays.cpp](displays.cpp)). A picture shows each
display in use where it sits beside the others, numbered and named by its EDID, or as the built-in
display, or by its connector ([arrangement.h](arrangement.h)). Dragging one there and letting it go
asks the compositor to put it there (`Compositor.placeOutput`), which moves it the least that has it
touch another without overlapping, and lines it up with a neighbor within a few units
([windows.md](../../services/windows.md#workspaces)); the picture then shows where it went. The
compositor keeps that for the set of displays connected. Below the picture each display has its
connector, whether it is built in or in use, a Resolution drop-down of the modes it
offers, each that the display's driver says it sends with its color subsampled marked "(subsampled
color)" (`subsampled` in `OutputMode`, [display.capnp](../../drivers/display.capnp)), and a Scale
drop-down of the scales the compositor offers it at its mode (`scales` in `OutputUse`), each named
with how many logical units an inch of the display holds at it where its size is known, as
"160% (142 ppi)", which write its entry in `system.display.displays`, by identity
([windows.md](../../services/windows.md#coordinates-and-scaling)), and a Color drop-down:
Automatic, which is what its EDID says, sRGB, Display P3, Adobe RGB, and the ICC profiles found in
`/User/Color` and `/Desktop/Color`, which writes its `color` there; below it, what the compositor
took the display to show and how much of sRGB and Display P3 that covers (`DisplayColor`). A display
whose mode offers variable refresh has a Variable refresh check box, on unless turned off, which
writes its `variableRefresh` there. A display with a mode that offers HDR has an HDR check box,
which is off at a mode that does not, and while it is lit in HDR an SDR brightness slider in place
of the Color drop-down, in cd/m²; they write its
`hdr` and `hdrWhite` there ([HDR displays](../../services/color.md#hdr-displays)). One that will not
light in HDR has its `hdr` turned off again. A built-in panel that shows HDR by raising its backlight
([HDR on the built-in panel](../../services/color.md#hdr-on-the-built-in-panel)) has the check box
alone, on unless turned off, and keeps its Color drop-down. The
built-in display also has a Brightness slider, which writes `system.display.brightness` as it
moves. Last, the Night light section: when (off, sunset to sunrise, or between two times chosen by
the half hour) and a Warmth slider with its color temperature beside it, which write
`system.display`'s `nightLight`, `nightFrom`, `nightTo` and `nightTemperature` at each change. See
[color management](../../services/color.md). The page reads the displays each time it is
chosen and after each change, waiting up to a second for the compositor to take a scale or color
and five for it to light the display at a mode or in HDR; a display plugged in while it is shown appears the
next time. It acts at once, as the Privacy page does, and Settings declares
`windows:displays` for it.

## Mouse

The Mouse page stands in for the `system.mouse` domain, which the list does not name, so
`Settings --domain system.mouse` and a `settings:system.mouse` intent open on it, as do
`Settings --domain mouse` and `settings:mouse`. It shows the mice, pointing sticks and tablets the
compositor reads, as `Compositor.pointers` reports them ([mice.cpp](mice.cpp)), each under its name,
mice and sticks first: a mouse or stick has a Speed slider and an Acceleration check box, and a
pointer with a wheel has Natural scrolling and Wheel acceleration check boxes. A tablet without a
wheel has nothing to set and is not shown. Each control writes its value in the pointer's entry in
`system.mouse.devices`, by identity
([windows.md](../../services/windows.md#mouse-and-touchpad-settings)): a check box at once, and the
slider once it has stopped moving for half a second, as the form's are. A pointer without an entry
shows the domain's own values, which the page leaves alone. The page reads the pointers each time
it is chosen; one plugged in while it is shown appears the next time. Touchpads keep their own
domain, `system.touchpad`, shown as a form.

## Privacy

The Privacy page is listed with the domains, but is not one: what each application was
allowed, as the [Policy service](../../services/policy.md#the-privacy-page) keeps it
([privacy.cpp](privacy.cpp)). `Settings --domain privacy`, or a `settings:privacy` intent, opens on
it. What an application has without being asked, such as its windows and its sound, is not kept, so
it is not listed.

A table lists, by name, each application something is kept for, each installed bundle and Linux, so
that a folder can be chosen for a program that never shows a file dialog itself, and each sandbox
allowed or refused one of the person's keys on the [key sheet](../../services/policy.md#keys).
Beside each it sums up what it was allowed: the uses approved on its review sheet, in a word or two,
and how many folders, recent documents and keys. An answer about a key is an application's when its
sandbox is the one the Loader makes for that application, `app-` and its program's name. Below the
table is the one selected, with its program's path for an installed bundle:

- what it was approved on its review sheet, each with Revoke, which declines it, and "Not allowed:"
  and what it was not;
- the folders chosen for it, each seen or seen and changed, with Remove;
- Add Folder and Add Writable Folder, which show the system's Choose Folder dialog for it
  ([chosen folders](../../services/open.md#chosen-folders)), so that it sees the folder chosen
  every time it starts;
- how many recent documents it may open again, with Show, which lists each with Forget, and Forget
  All ([recent documents](../../services/open.md#recent-documents));
- each key it may use or was refused, with Ask Again, which forgets the answer so that the key's
  next use there asks again;
- Ask Again, for one with answers, which forgets them so that its review sheet asks again the next
  time it is opened.

What each button does is its tooltip. Each acts at once, as the form's edits are saved, and the
status bar says what was done. What is taken away applies from the application's
next start. The page reads the list again each time it is chosen and after each change, so what
changed while another page was shown appears then, and keeps the same row selected. Settings holds
`policy:manage` and `open:folders` for it, which no bundle may declare.

## About

The About page is listed with the domains, but is not one: which build of the system this is, for
a bug report to name ([about.cpp](about.cpp)). `Settings --domain about`, or a `settings:about`
intent, opens on it. It shows the [version](../../building.md#releases) and the processor's
architecture, as `uname` gives them, and the start of the system volume's
[seal](../../services/storage.md#compression-and-sealing), which `Vfs.mounts` reports for `/Desktop`
and which names the build exactly; a system volume without a seal shows none.

## Encryption

The Encryption page is listed with the domains, but is not one: how the user volume and the other
volumes the namespace has mounted are encrypted ([encryption.cpp](encryption.cpp)).
`Settings --domain encryption`, or a `settings:encryption` intent, opens on it. It asks
`Vfs.encryption` of each mount that answers, and shows each locked, encrypted, not encrypted, or how
far a conversion has got and why it stopped, if it has, reading them again every two seconds while
one converts ([storage.md](../../services/storage.md#converting)).

Under the user volume's state, Encrypt, or New Key and Decrypt, and Password each have the
[Lock service](../../services/lock.md#encrypting-the-user-volume) ask the person on the trusted
path, and are disabled while a conversion goes on. The other volumes are listed only: `lock encrypt`,
`decrypt` and `rekey` convert them, under their own passwords. Settings holds `lock` for it, which
any program may open. What each button does is its tooltip, and the status bar says what was not
done.

## Remote Login

The Remote Login page is listed with the domains, but is not one: who may log in to this computer
from another with SSH, as the [Policy service](../../services/policy.md#remote-login) keeps it
([remotelogin.cpp](remotelogin.cpp)). `Settings --domain remote-login`, or a `settings:remote-login`
intent, opens on it.

Its check boxes let other computers log in, only let them through a VPN, and keep this one awake for
them while it is plugged in. The last is an ordinary setting
([staying awake](../../services/ssh.md#staying-awake)). Below them, while it is on, are
the [local name](../../services/network.md#local-names) and addresses to connect to, the fingerprint of this computer's key, and who is logged in, each with
End. Then comes each key that may log in,
by its name, its fingerprint and when and from where it last logged in, with the [sandbox
profile](../../library/loader.md#sandbox-profiles) what it runs is under, whether it can start system
programs, and Remove. Add a key takes the line of the other computer's `.pub` file, pasted or from
the file Choose shows, and names the key by what the line ends with until another name is typed.
**Add a Computer** takes none, and adds the key another computer offers when it runs `ssh` within two
minutes, under the name typed or its address
([adding a computer](../../services/policy.md#adding-a-computer)).

Each control acts at once. What lets in more than before shows a sheet, and a control goes back to
what is so where the person does not agree. Settings holds `policy:manage` for it.

## VPN

The VPN page is listed with the domains, but is not one ([vpn.cpp](vpn.cpp)).
`Settings --domain vpn`, or a `settings:vpn` intent, opens on it. It lists each
[tunnel provider](../../services/network.md#providers) installed in `/User/Apps`, as the application
catalog does, by its name and its program's path, with an On checkbox, which writes
`system.network`'s `tunnels` at once, as the Privacy page acts. The network service starts or ends the
provider when the setting changes.

Under the checkbox is how the provider is doing, which follows `Network.providers` while Settings runs:
whether it is connected, or why it is not running. One that asks the person to sign in has a Sign In
button, which opens its page in the browser, and the button's tooltip is the page's address. Settings
has the scope `network:providers` for these only when it is opened as itself, as the launcher does.
Started from a shell, with no window open already, it turns providers on and off and shows neither.

## Launcher

The Launcher page stands in for the `system.launcher` domain, as the Display page does for
`system.display`, so `Settings --domain system.launcher` and a `settings:system.launcher` intent
open on it, as do `Settings --domain launcher` and `settings:launcher` ([launcher.cpp](launcher.cpp)).
It lists every application that can be in the launcher's Apps, as the application catalog does, each
with a checkbox that is checked while the launcher lists it: the system's, those installed in
`/User/Apps`, and then, under the name of each application that
[keeps entries for itself](../../services/open.md#kept-entries), its own, such as those in Linux and
a browser's web applications. One in Linux has the environment and the desktop entry it is from as
its tooltip. A checkbox [hides or shows](../shell/launcher.md#hidden-applications) its application
at once, as the Privacy page acts. The page reads the catalog and the domain each time it is chosen.

## Media Extensions

The Media Extensions page stands in for the `system.media` domain, as the Display page does for
`system.display`, so `Settings --domain system.media` and a `settings:system.media` intent open on
it, as do `Settings --domain media` and `settings:media` ([media.cpp](media.cpp)). It lists each
[media extension](../../library/media/extensions.md) installed in `/User/Apps`, as the application
catalog does: its name and its program's path, the containers it reads and the codecs it decodes by
the names a person knows them by, what else its manifest names that the system does not, and a Use
checkbox, which writes `system.media.disabled` at once, as the Privacy page acts. What is turned off
applies to what is opened from then on. The page reads the catalog and the domain each time it is
chosen.

## Default Apps

The Default Apps page stands in for the `system.opening` domain, so `Settings --domain
system.opening` and a `settings:system.opening` intent open on it, as do `Settings --domain
defaults` and `settings:defaults` ([defaults.cpp](defaults.cpp)). It shows which application opens
what, as the [Open service](../../services/open.md#choosing-an-application) would choose it, by the
order [applications/ranking.h](../../user-include/applications/ranking.h) gives, and changes it:

- **Files**: a table of each type in the [registry](../../services/open.md#file-types) that some
  installed application opens, but data, by its description, with its extensions and the
  application that opens it, and of each broader type such a type conforms to, such as sounds,
  which no application may open itself, opening with what all the types beneath it open with, or
  "Several". Each type is beneath the first broader type it conforms to but data, such as PNG
  pictures beneath pictures, and those beneath are shown when it is opened, as an outline's rows
  are.
- **Links**: a table of each URL scheme an installed application opens, and the application that
  opens it.

Below each table, Open with is a drop-down of the applications that open the selected row, in the
order they would be chosen, or for a type no application opens itself, those that open a type
beneath it, the entries applications keep that open it among them, such as a browser's web apps
([kept entries](../../services/open.md#kept-entries)), named as the launcher names them; it is
disabled where only one does. Choosing one writes it to `schemes`, or to
`types`, as the Files window's Open With dialog does, for the row's type if it opens it and for
each type beneath it that it opens and would not open otherwise, so a choice for a type covers what
is beneath it. Use Default, enabled where the row or a type beneath it has a choice, resets those,
so the system chooses again. Each acts at once, as the Privacy page does, and the page reads the
catalog, the registry and the choices again each time it is chosen and after each change.

The [plumbing](../../services/open.md#plumbing) rules that Super+Shift+O follows are a domain of their
own, `system.plumbing`, which the list names Open Selection.

## Application settings windows

An application shows its own settings in a window of its own, 496 by 540 units, built the same
way:
[`FormWindow`](../../user-include/ui/settings/window.h) over a `Registry` that holds
only the application's domain, opened with `domain::openApplication` and given to
it with `Registry::adopt`. `Terminal --settings` is the Terminal's, which the Terminal's menu
and Super+, open; see [services/terminal.md](../../services/terminal.md#settings). The form, the text
spelling it shares with the command line, and the window are headers in libui, under
[user-include/ui/settings](../../user-include/ui/settings).

`Settings --smoke` presents one frame and closes with a save waiting for its edits to settle, as
`Terminal --settings --smoke` does. The target integration suite checks that each edit is saved as
it is made, and shutdown while a save is waiting for its timer and a frame for presentation.

## Changes made elsewhere

While the window is open it keeps a
[`Watcher`](../../user-include/settings/watcher.h) for every domain, so a value
changed by `Settings set`, by another program or by editing
`/User/Settings/<Domain>.json` is shown without reopening the window. See
[Following changes](../../library/settings.md#following-changes) for when a
change is noticed.

- A control that has not been edited shows the new value, and the status bar
  says the window was updated.
- A control being edited, such as a field being typed in, keeps the edit. Its caption names the new
  stored value (`Host name [changed elsewhere to studio]`) until the edit is changed to match it
  or saved, and the status bar says finishing the edit saves it over that, as it does.
- A read-only key always shows the new value.
- A file that will not parse or does not match its schema leaves the window as
  it was, and the status bar names the error.

A save reads every domain's files again before writing, so a change the watcher
has not reported yet is taken the same way. Because only edited keys are
written, a key changed elsewhere and not edited here keeps its new value. A
change that lands between that read and the write can still be written over;
the gap is one file read and one write, not the watcher's delay.

[`Form::refresh`](../../user-include/ui/settings/form.h) holds the rules above and is
covered by the [host test](controls_test.cpp); the watching itself is in
[window.h](../../user-include/ui/settings/window.h), because `Watcher` uses libbase-cpp
and is not in the host build.
